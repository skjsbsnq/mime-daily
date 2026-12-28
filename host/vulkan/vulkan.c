/*
 * runs guest Vulkan connections on the host driver. each connection executes calls in ring order and maps
 * guest ids to host handles. VK_EXT_external_memory_host imports mapped guest RAM without copies. command
 * buffers arrive as complete streams and are recorded when the guest ends them.
 */
#include "../gpu/gpu.h"
#include "display.h"
#include "mvk_host.h"
#include "fifo_device.h"
#include "host_profile.h"
#include "video.h"
#include "import-buffer.h"
#include <mime/mvk_wsi_fifo.h>

#ifdef __APPLE__
#include "../vkmetal/vkmetal.h"
#endif

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#ifndef __APPLE__
#include <sys/resource.h>
#endif

#include <time.h>
#include <unistd.h>

static void dump_hook(MvkConnection *c);
static void shader_cache_init(MvkConnection *c, const void *settings, size_t size);
static void shader_cache_close(MvkConnection *c);
static void publish_device_loss(MvkConnection *c);

/* Diagnostic state is independent of the watch lock and never protects Vulkan
 * object lifetime. The connection owns notes/resets; watcher and idle polling
 * may observe/publish concurrently. No profiler API is called under this lock. */
typedef struct MvkMirrorSample {
    uint64_t semaphore, value, serial, submitted_ns, id, last_incomplete_ns;
    bool observed, published;
} MvkMirrorSample;

typedef struct MvkMirrorProfile {
    pthread_mutex_t lock;
    MvkMirrorSample slots[MVK_MIRRORS];
} MvkMirrorProfile;

static void mirror_profile_reset(MvkConnection *c, uint32_t slot)
{
    MvkMirrorProfile *p = c->mirror_profile;
    if (!p)
        return;
    pthread_mutex_lock(&p->lock);
    if (slot < MVK_MIRRORS)
        memset(&p->slots[slot], 0, sizeof(p->slots[slot]));
    else
        memset(p->slots, 0, sizeof(p->slots));
    pthread_mutex_unlock(&p->lock);
}

static void mirror_profile_note(MvkConnection *c, uint32_t slot, VkSemaphore sem, uint64_t value,
                                uint64_t serial, uint64_t submitted_ns)
{
    MvkMirrorProfile *p = c->mirror_profile;
    if (!p)
        return;
    uint64_t id = MhpNextId(c->profile);
    pthread_mutex_lock(&p->lock);
    MvkMirrorSample previous = p->slots[slot];
    p->slots[slot] = (MvkMirrorSample){.semaphore = (uint64_t)sem, .value = value, .serial = serial,
        .submitted_ns = submitted_ns, .id = id};
    pthread_mutex_unlock(&p->lock);
    MhpCount(c->profile, "mirror_signal_notes", 1);
    if (previous.id && !previous.observed)
        MhpCount(c->profile, "mirror_latest_target_replaced_unobserved", 1);
    if (__atomic_load_n(&c->header->mirror[slot], __ATOMIC_ACQUIRE) >= value)
        MhpCount(c->profile, "mirror_already_published_before_note", 1);
    if (!(id % 64)) {
        MhpTrace(c->profile, "mirror_submit", id, (uint64_t)sem, value, submitted_ns, 0, slot);
        MhpTrace(c->profile, "mirror_submit_serial", id, (uint64_t)sem, serial, submitted_ns, 0, slot);
    }
}

/* These ages start at host driver submit return. The first successful counter
 * observation is an upper bound on completion visibility, not the GPU's exact
 * completion instant. Only the latest noted target per slot is correlated. */
static MvkMirrorSample mirror_profile_capture(MvkConnection *c, uint32_t slot, VkSemaphore sem, uint64_t value,
                                              uint64_t at_ns, uint64_t read_begin_ns, bool published)
{
    MvkMirrorProfile *p = c->mirror_profile;
    MvkMirrorSample sample = {};
    if (!p || slot >= MVK_MIRRORS)
        return sample;
    pthread_mutex_lock(&p->lock);
    MvkMirrorSample *s = &p->slots[slot];
    bool already = published ? s->published : s->observed;
    if (s->id && s->semaphore == (uint64_t)sem && !already && at_ns >= s->submitted_ns) {
        if (value >= s->value) {
            if (published)
                s->published = true;
            else
                s->observed = true;
            sample = *s;
        } else if (!published && read_begin_ns >= s->submitted_ns && read_begin_ns > s->last_incomplete_ns) {
            /* A driver read returned an older value. Its start (not the
             * return) conservatively bounds timeline visibility from below. */
            s->last_incomplete_ns = read_begin_ns;
        }
    }
    pthread_mutex_unlock(&p->lock);
    return sample;
}

static void mirror_profile_observed(MvkConnection *c, const MvkMirrorSample *sample, uint32_t slot,
                                    VkSemaphore sem, uint64_t value, uint64_t observed_ns)
{
    if (!sample->id)
        return;
    uint64_t age = observed_ns - sample->submitted_ns;
    MhpAdd(c->profile, "mirror_submit_to_observed", age);
    if (!(sample->id % 64))
        MhpTrace(c->profile, "mirror_observed", sample->id, (uint64_t)sem, value, observed_ns, age, slot);
}

static void mirror_profile_published(MvkConnection *c, const MvkMirrorSample *sample, uint32_t slot,
                                     VkSemaphore sem, uint64_t value, uint64_t published_ns,
                                     uint64_t wait_begin_ns, uint64_t wait_return_ns, uint64_t lock_begin_ns,
                                     uint64_t lock_end_ns, uint64_t observed_ns, uint64_t get_ns, uint64_t irq_ns)
{
    MhpCount(c->profile, "mirror_publications", 1);
    if (wait_return_ns && published_ns >= wait_return_ns)
        MhpAdd(c->profile, "watch_return_to_publish", published_ns - wait_return_ns);
    if (irq_ns && irq_ns >= published_ns)
        MhpAdd(c->profile, "watch_publish_to_irq", irq_ns - published_ns);
    if (!sample->id) {
        MhpCount(c->profile, "mirror_publications_without_latest_note", 1);
        return;
    }
    uint64_t age = published_ns - sample->submitted_ns;
    MhpAdd(c->profile, "mirror_submit_to_publish", age);
    /* Both endpoints are host MONOTONIC. A successful driver counter read
     * bounds when the target became visible, not when the GPU executed it. */
    if (published_ns >= observed_ns)
        MhpAdd(c->profile, "mirror_ready_to_publish_lower", published_ns - observed_ns);
    if (sample->last_incomplete_ns && sample->last_incomplete_ns <= observed_ns && published_ns >= observed_ns) {
        MhpAdd(c->profile, "mirror_ready_to_publish_upper", published_ns - sample->last_incomplete_ns);
        MhpAdd(c->profile, "mirror_visibility_bracket_width", observed_ns - sample->last_incomplete_ns);
    } else {
        MhpCount(c->profile, "mirror_ready_to_publish_no_upper", 1);
    }
    if (!(sample->id % 64)) {
        MhpTrace(c->profile, "mirror_published", sample->id, (uint64_t)sem, value, published_ns, age, slot);
        if (wait_return_ns) {
            MhpTrace(c->profile, "mirror_wait", sample->id, (uint64_t)sem, value,
                      wait_return_ns, wait_return_ns - wait_begin_ns, slot);
            MhpTrace(c->profile, "mirror_watch_lock", sample->id, (uint64_t)sem, value,
                      lock_end_ns, lock_end_ns - lock_begin_ns, slot);
        }
        MhpTrace(c->profile, "mirror_counter", sample->id, (uint64_t)sem, value, observed_ns, get_ns, slot);
        if (irq_ns)
            MhpTrace(c->profile, "mirror_irq", sample->id, (uint64_t)sem, value, irq_ns, irq_ns - published_ns, slot);
    }
}


#define MAX_CONNECTIONS 64
#define MAX_PHYSICAL_DEVICES 16
#define MAX_IDS (64u << 20)


static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static MvkConnection *g_connections[MAX_CONNECTIONS];

/* ------------------------------------------------------------------ handles. */

static uint64_t mix(uint64_t v)
{
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    v ^= v >> 33;
    return v;
}

static void reverse_put(MvkConnection *c, uint64_t handle, uint64_t id)
{
    if (!handle)
        return;
    if ((c->reverse_used + 1) * 2 > c->reverse_size) {
        size_t old = c->reverse_size;
        typeof(c->reverse) prev = c->reverse;
        size_t size = old ? old * 2 : 1024;
        typeof(c->reverse) next = calloc(size, sizeof(*c->reverse));
        if (!next)
            return;
        c->reverse = next;
        c->reverse_size = size;
        c->reverse_used = 0;
        for (size_t i = 0; i < old; i++)
            if (prev[i].handle)
                reverse_put(c, prev[i].handle, prev[i].id);
        free(prev);
    }
    size_t mask = c->reverse_size - 1;
    for (size_t i = mix(handle) & mask;; i = (i + 1) & mask) {
        if (!c->reverse[i].handle || c->reverse[i].handle == handle) {
            if (!c->reverse[i].handle)
                c->reverse_used++;
            c->reverse[i].handle = handle;
            c->reverse[i].id = id;
            return;
        }
    }
}

static bool reverse_reserve(MvkConnection *c, size_t additional)
{
    if (additional > SIZE_MAX - c->reverse_used ||
        c->reverse_used + additional > SIZE_MAX / 2)
        return false;
    size_t need = c->reverse_used + additional;
    size_t size = c->reverse_size ? c->reverse_size : 1024;
    while (need * 2 > size) {
        if (size > SIZE_MAX / 2)
            return false;
        size *= 2;
    }
    if (size == c->reverse_size)
        return true;
    typeof(c->reverse) next = calloc(size, sizeof(*next));
    if (!next)
        return false;
    size_t old = c->reverse_size;
    typeof(c->reverse) prev = c->reverse;
    c->reverse = next;
    c->reverse_size = size;
    c->reverse_used = 0;
    for (size_t i = 0; i < old; i++) {
        if (!prev[i].handle)
            continue;
        size_t mask = size - 1;
        for (size_t at = mix(prev[i].handle) & mask;; at = (at + 1) & mask)
            if (!next[at].handle) {
                next[at] = prev[i];
                c->reverse_used++;
                break;
            }
    }
    free(prev);
    return true;
}

static uint64_t reverse_get(MvkConnection *c, uint64_t handle)
{
    if (!c->reverse_size || !handle)
        return 0;
    size_t mask = c->reverse_size - 1;
    for (size_t i = mix(handle) & mask; c->reverse[i].handle; i = (i + 1) & mask)
        if (c->reverse[i].handle == handle)
            return c->reverse[i].id;
    return 0;
}

static void reverse_del(MvkConnection *c, uint64_t handle)
{
    if (!c->reverse_size || !handle)
        return;
    size_t mask = c->reverse_size - 1, i = mix(handle) & mask;
    while (c->reverse[i].handle && c->reverse[i].handle != handle)
        i = (i + 1) & mask;
    if (!c->reverse[i].handle)
        return;
    c->reverse[i].handle = 0;
    c->reverse[i].id = 0;
    c->reverse_used--;
    for (size_t j = (i + 1) & mask; c->reverse[j].handle; j = (j + 1) & mask) {
        uint64_t h = c->reverse[j].handle, id = c->reverse[j].id;
        c->reverse[j].handle = 0;
        c->reverse[j].id = 0;
        c->reverse_used--;
        reverse_put(c, h, id);
    }
}

/* ------------------------------------------------------------------ objects left alive. */

static void live_put(MvkConnection *c, uint64_t handle, uint32_t kind)
{
    size_t mask = c->live_size - 1, i = mix(handle) & mask;
    while (c->live[i].handle && c->live[i].handle != handle)
        i = (i + 1) & mask;
    if (!c->live[i].handle)
        c->live_used++;
    c->live[i].handle = handle;
    c->live[i].kind = kind;
}

void mvk_track(MvkConnection *c, uint64_t handle, int kind)
{
    if (!handle || kind <= MVK_KIND_NONE)
        return;
    pthread_mutex_lock(&c->live_lock);
    if ((c->live_used + 1) * 2 > c->live_size) {
        size_t old = c->live_size;
        typeof(c->live) prev = c->live, next = calloc(old ? old * 2 : 1024, sizeof(*c->live));
        if (!next) {
            pthread_mutex_unlock(&c->live_lock);
            return;
        }
        c->live = next;
        c->live_size = old ? old * 2 : 1024;
        c->live_used = 0;
        for (size_t i = 0; i < old; i++)
            if (prev[i].handle)
                live_put(c, prev[i].handle, prev[i].kind);
        free(prev);
    }
    live_put(c, handle, (uint32_t)kind);
    pthread_mutex_unlock(&c->live_lock);
}

void mvk_forget(MvkConnection *c, uint64_t handle)
{
    if (!handle)
        return;
    pthread_mutex_lock(&c->live_lock);
    if (c->live_size) {
        size_t mask = c->live_size - 1, i = mix(handle) & mask;
        while (c->live[i].handle && c->live[i].handle != handle)
            i = (i + 1) & mask;
        if (c->live[i].handle) {
            c->live[i].handle = 0;
            c->live_used--;
            for (size_t j = (i + 1) & mask; c->live[j].handle; j = (j + 1) & mask) {
                uint64_t h = c->live[j].handle;
                uint32_t k = c->live[j].kind;
                c->live[j].handle = 0;
                c->live_used--;
                live_put(c, h, k);
            }
        }
    }
    pthread_mutex_unlock(&c->live_lock);
}

static int by_kind(const void *a, const void *b)
{
    const typeof(*((MvkConnection *)0)->live) *x = a, *y = b;
    return (int)x->kind - (int)y->kind;
}

static void unbind_handle(MvkConnection *c, uint64_t handle);

/* with the device idle, destroys objects the process left alive before destroying the device. */
static bool destroy_leftovers(MvkConnection *c)
{
#ifdef __linux__
    if (c->vram_types && !mvk_vram_disable(c))
        return false;
#endif
    /* Command buffers are owned by their pools and have no separate live entry. */
    if (c->buffer_pool_used) {
        for (size_t i = 0; i < c->buffer_pool_size; i++)
            if (c->buffer_pools[i].buffer)
                unbind_handle(c, (uint64_t)(uintptr_t)c->buffer_pools[i].buffer);
        memset(c->buffer_pools, 0, c->buffer_pool_size * sizeof(*c->buffer_pools));
        c->buffer_pool_used = 0;
    }
    pthread_mutex_lock(&c->live_lock);
    size_t n = 0;
    for (size_t i = 0; i < c->live_size; i++)
        if (c->live[i].handle)
            c->live[n++] = c->live[i];
    qsort(c->live, n, sizeof(*c->live), by_kind);
    for (size_t i = 0; i < n && c->device; i++) {
        if (c->live[i].kind == MVK_KIND_VkCommandPool)
            unbind_handle(c, c->live[i].handle);
        mvk_destroy_kind(&c->fn, c->device, (int)c->live[i].kind, c->live[i].handle);
    }
    free(c->live);
    c->live = nullptr;
    c->live_size = c->live_used = 0;
    pthread_mutex_unlock(&c->live_lock);
    return true;
}

/* command pool ownership prevents concurrent recording through the same pool. */
static void pool_of_put(MvkConnection *c, VkCommandBuffer buffer, VkCommandPool pool)
{
    if (!buffer)
        return;
    if ((c->buffer_pool_used + 1) * 2 > c->buffer_pool_size) {
        size_t old = c->buffer_pool_size;
        typeof(c->buffer_pools) prev = c->buffer_pools;
        size_t size = old ? old * 2 : 256;
        typeof(c->buffer_pools) next = calloc(size, sizeof(*c->buffer_pools));
        if (!next)
            return;
        c->buffer_pools = next;
        c->buffer_pool_size = size;
        c->buffer_pool_used = 0;
        for (size_t i = 0; i < old; i++)
            if (prev[i].buffer)
                pool_of_put(c, prev[i].buffer, prev[i].pool);
        free(prev);
    }
    size_t mask = c->buffer_pool_size - 1;
    for (size_t i = mix((uint64_t)(uintptr_t)buffer) & mask;; i = (i + 1) & mask)
        if (!c->buffer_pools[i].buffer || c->buffer_pools[i].buffer == buffer) {
            if (!c->buffer_pools[i].buffer)
                c->buffer_pool_used++;
            c->buffer_pools[i].buffer = buffer;
            c->buffer_pools[i].pool = pool;
            return;
        }
}

static bool pool_of_reserve(MvkConnection *c, size_t additional)
{
    if (additional > SIZE_MAX - c->buffer_pool_used ||
        c->buffer_pool_used + additional > SIZE_MAX / 2)
        return false;
    size_t need = c->buffer_pool_used + additional;
    size_t size = c->buffer_pool_size ? c->buffer_pool_size : 256;
    while (need * 2 > size) {
        if (size > SIZE_MAX / 2)
            return false;
        size *= 2;
    }
    if (size == c->buffer_pool_size)
        return true;
    typeof(c->buffer_pools) next = calloc(size, sizeof(*next));
    if (!next)
        return false;
    size_t old = c->buffer_pool_size;
    typeof(c->buffer_pools) prev = c->buffer_pools;
    c->buffer_pools = next;
    c->buffer_pool_size = size;
    c->buffer_pool_used = 0;
    for (size_t i = 0; i < old; i++) {
        if (!prev[i].buffer)
            continue;
        size_t mask = size - 1;
        for (size_t at = mix((uint64_t)(uintptr_t)prev[i].buffer) & mask;; at = (at + 1) & mask)
            if (!next[at].buffer) {
                next[at] = prev[i];
                c->buffer_pool_used++;
                break;
            }
    }
    free(prev);
    return true;
}

static VkCommandPool pool_of(MvkConnection *c, VkCommandBuffer buffer)
{
    if (!c->buffer_pool_size || !buffer)
        return VK_NULL_HANDLE;
    size_t mask = c->buffer_pool_size - 1;
    for (size_t i = mix((uint64_t)(uintptr_t)buffer) & mask; c->buffer_pools[i].buffer; i = (i + 1) & mask)
        if (c->buffer_pools[i].buffer == buffer)
            return c->buffer_pools[i].pool;
    return VK_NULL_HANDLE;
}

static void pool_of_del(MvkConnection *c, VkCommandBuffer buffer)
{
    if (!c->buffer_pool_size || !buffer)
        return;
    size_t mask = c->buffer_pool_size - 1, i = mix((uint64_t)(uintptr_t)buffer) & mask;
    while (c->buffer_pools[i].buffer && c->buffer_pools[i].buffer != buffer)
        i = (i + 1) & mask;
    if (!c->buffer_pools[i].buffer)
        return;
    c->buffer_pools[i].buffer = VK_NULL_HANDLE;
    c->buffer_pools[i].pool = VK_NULL_HANDLE;
    c->buffer_pool_used--;
    for (size_t j = (i + 1) & mask; c->buffer_pools[j].buffer; j = (j + 1) & mask) {
        VkCommandBuffer b = c->buffer_pools[j].buffer;
        VkCommandPool p = c->buffer_pools[j].pool;
        c->buffer_pools[j].buffer = VK_NULL_HANDLE;
        c->buffer_pools[j].pool = VK_NULL_HANDLE;
        c->buffer_pool_used--;
        pool_of_put(c, b, p);
    }
}

static void pool_of_del_pool(MvkConnection *c, VkCommandPool pool)
{
    if (!c->buffer_pool_size || !pool)
        return;
    for (size_t i = 0; i < c->buffer_pool_size; i++) {
        /* Deletion may move another buffer into this slot. */
        while (c->buffer_pools[i].buffer && c->buffer_pools[i].pool == pool) {
            VkCommandBuffer buffer = c->buffer_pools[i].buffer;
            unbind_handle(c, (uint64_t)(uintptr_t)buffer);
            pool_of_del(c, buffer);
        }
    }
}

#define CHUNK_BITS 16u
#define CHUNK_IDS (1u << CHUNK_BITS)
#define CHUNKS (MAX_IDS >> CHUNK_BITS)

static inline uint64_t table_get(MvkConnection *c, uint64_t id)
{
    if (__builtin_expect(id - 1u < CHUNK_IDS - 1u, 1)) {
        uint64_t *c0 = __atomic_load_n(&c->handle_chunk0, __ATOMIC_ACQUIRE);
        return c0 ? __atomic_load_n(&c0[id], __ATOMIC_ACQUIRE) : 0;
    }
    if (!id || id >= MAX_IDS || !c->handle_chunks)
        return 0;
    uint64_t *chunk = __atomic_load_n(&c->handle_chunks[id >> CHUNK_BITS], __ATOMIC_ACQUIRE);
    return chunk ? __atomic_load_n(&chunk[id & (CHUNK_IDS - 1)], __ATOMIC_ACQUIRE) : 0;
}

/* the connection's thread alone sets handles. */
static uint64_t *table_chunk(MvkConnection *c, uint64_t id, bool create)
{
    if (!id || id >= MAX_IDS || !c->handle_chunks)
        return nullptr;
    uint32_t ci = (uint32_t)(id >> CHUNK_BITS);
    uint64_t *chunk = c->handle_chunks[ci];
    if (!chunk && create) {
        chunk = calloc(CHUNK_IDS, sizeof(uint64_t));
        if (!chunk)
            return nullptr;
        __atomic_store_n(&c->handle_chunks[ci], chunk, __ATOMIC_RELEASE);
        if (ci == 0)
            __atomic_store_n(&c->handle_chunk0, chunk, __ATOMIC_RELEASE);
    }
    return chunk;
}

static void table_set(MvkConnection *c, uint64_t id, uint64_t handle)
{
    uint64_t *chunk = table_chunk(c, id, handle != 0);
    if (!chunk)
        return;
    __atomic_store_n(&chunk[id & (CHUNK_IDS - 1)], handle, __ATOMIC_RELEASE);
}

static void bind(MvkConnection *c, uint64_t id, uint64_t handle)
{
    if (!id || id >= MAX_IDS)
        return;
    uint64_t old = handle ? 0 : table_get(c, id);
    table_set(c, id, handle);
    if (handle)
        reverse_put(c, handle, id);
    else if (old)
        reverse_del(c, old);
}

static void unbind_handle(MvkConnection *c, uint64_t handle)
{
    uint64_t id = reverse_get(c, handle);
    if (id && table_get(c, id) == handle)
        bind(c, id, 0);
    else if (id)
        reverse_del(c, handle);
}

static uint64_t await_id(MvkConnection *c, uint64_t id);
static void stop_watcher(MvkConnection *c);

static uint64_t await_id_aside(MvkConnection *c, uint64_t id);

/* the recording worker, separate from the connection thread. */
static __thread bool t_recorder;

/*
 * an unbound id may be an asynchronous pipeline creation. the connection thread waits and binds it; recording
 * workers wait and take its handle directly.
 */
static inline uint64_t lookup(MvkConnection *c, uint64_t id)
{
    uint64_t handle = table_get(c, id);
    if (__builtin_expect(!handle && id, 0)) {
        if (__atomic_load_n(&c->jobs, __ATOMIC_ACQUIRE))
            handle = t_recorder ? await_id_aside(c, id) : await_id(c, id);
        if (!handle)
            handle = table_get(c, id);
    }
    return handle;
}

uint64_t mvk_lookup(MvkConnection *c, uint64_t id)
{
    return lookup(c, id);
}

void mvk_bind(MvkConnection *c, uint64_t id, uint64_t handle)
{
    bind(c, id, handle);
}

bool mvk_cas_handle(MvkConnection *c, uint64_t id, uint64_t expected, uint64_t replacement)
{
    if (!id || id >= MAX_IDS || !c->handle_chunks)
        return false;
    uint64_t *chunk = __atomic_load_n(&c->handle_chunks[id >> CHUNK_BITS], __ATOMIC_ACQUIRE);
    if (!chunk)
        return false;
    return __atomic_compare_exchange_n(&chunk[id & (CHUNK_IDS - 1)], &expected, replacement, false, __ATOMIC_RELEASE,
                                       __ATOMIC_RELAXED);
}

/* an id that names nothing, as an object whose creation failed, is not passed to the driver as null. */
uint64_t mvk_get_handle(MvkDecoder *d, int dispatchable)
{
    uint64_t id = mvk_get_u64(d), handle = lookup(d->owner, id);
    if (id && !handle)
        d->error = 1;
    return handle;
}

void mvk_bind_id(MvkCall *c, uint64_t id, uint64_t handle)
{
    bind(c->conn, id, handle);
}

uint64_t mvk_host_id(MvkEncoder *e, uint64_t handle)
{
    return reverse_get(e->owner, handle);
}

void mvk_check(MvkCall *c, VkResult result, const char *what)
{
    if (result < 0)
        mime_warn("vulkan: %s failed (%d)", what, (int)result);
    if (result == VK_ERROR_DEVICE_LOST && c)
        publish_device_loss(c->conn);
}

static void publish_device_loss(MvkConnection *c)
{
    if (!c || !c->header)
        return;
    if (!__atomic_exchange_n(&c->header->lost, 1, __ATOMIC_SEQ_CST)) {
        __atomic_add_fetch(&c->header->events, 1, __ATOMIC_RELEASE);
        mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
    }
    pthread_cond_broadcast(&c->watch_round);
}

void mvk_unsupported(MvkCall *c, const char *what)
{
    mime_warn("vulkan: the host driver has no %s", what);
    if (c->header.reply != MVK_NO_REPLY) {
        MvkEncoder *e = mvk_reply_begin(c);
        mvk_put_u32(e, (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT);
        mvk_reply_end(c);
    }
}

void mvk_malformed(MvkCall *c, const char *what)
{
    mime_warn("vulkan: malformed %s", what);
    if (c->header.reply != MVK_NO_REPLY) {
        MvkEncoder *e = mvk_reply_begin(c);
        mvk_put_u32(e, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
        mvk_reply_end(c);
    }
}

/* ------------------------------------------------------------------ replies and chains. */

/* the reply space starts with a status word the guest checks: 1 when the reply did not fit. */
MvkEncoder *mvk_reply_begin(MvkCall *c)
{
    /* calls with no waiting guest discard replies. */
    static uint8_t sink[16];
    if (c->header.reply == MVK_NO_REPLY) {
        c->out = (MvkEncoder){sink, sink + 8, sink + 8, 0, c->conn, nullptr};
        c->replying = 1;
        return &c->out;
    }
    uint8_t *base = c->conn->reply + c->header.reply;
    c->out = (MvkEncoder){base, base + 8, base + c->header.reply_size, 0, c->conn, nullptr};
    c->replying = 1;
    return &c->out;
}

void mvk_reply_end(MvkCall *c)
{
    if (c->header.reply == MVK_NO_REPLY)
        return;
    uint32_t status = c->out.overflow ? 1 : 0;
    memcpy(c->out.start, &status, 4);
}

void *mvk_get_chain(MvkDecoder *d)
{
    uint32_t type = mvk_get_u32(d);
    if (!type || d->error)
        return nullptr;
    void *s = mvk_get_chain_struct(d, (VkStructureType)type);
    if (!s)
        d->error = 1;
    return s;
}

/* allocates and links a zeroed output chain using the requested sTypes. */
void mvk_get_out_shape_into(MvkDecoder *d, void *dst, size_t size)
{
    VkBaseOutStructure *base = dst;
    memset(base, 0, size);
    base->sType = (VkStructureType)mvk_get_u32(d);
    VkBaseOutStructure *tail = base;
    for (;;) {
        uint32_t type = mvk_get_u32(d);
        if (!type || d->error)
            break;
        size_t n = mvk_struct_size((VkStructureType)type);
        if (!n) {
            d->error = 1;
            break;
        }
        VkBaseOutStructure *s = mvk_alloc(d, n);
        s->sType = (VkStructureType)type;
        tail->pNext = s;
        tail = s;
    }
}

void *mvk_get_out_shape(MvkDecoder *d, size_t size)
{
    void *s = mvk_alloc(d, size);
    mvk_get_out_shape_into(d, s, size);
    return s;
}

void mvk_reply_chain(MvkEncoder *e, const void *next)
{
    const VkBaseOutStructure *s = next;
    if (!s) {
        mvk_put_u32(e, 0);
        return;
    }
    mvk_put_u32(e, (uint32_t)s->sType);
    mvk_reply_chain_struct(e, s);
}

void mvk_put_chain(MvkEncoder *e, const void *next)
{
    mvk_put_u32(e, 0);
}

uint64_t mvk_dispatch_id(const void *object)
{
    return 0;
}

/* ------------------------------------------------------------------ instance and devices. */

#ifdef __APPLE__
/* mime's own Vulkan driver on Metal 4 runs in this process, see host/vkmetal. */
static bool load_library(MvkConnection *c)
{
    if (!c->library)
        c->library = dlopen(nullptr, RTLD_NOW);
    c->gipa = vkm_GetInstanceProcAddr;
    return c->library != nullptr;
}
#else
static bool load_library(MvkConnection *c)
{
    if (c->library)
        return true;
    /* keep NVIDIA's shader disk cache from evicting large UE5 games at its default cap. */
    setenv("__GL_SHADER_DISK_CACHE_SIZE", "2000000000", 0);
    setenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP", "1", 0);
    c->library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!c->library) {
        mime_warn("vulkan: no vulkan loader on the host (%s)", dlerror());
        return false;
    }
    c->gipa = (PFN_vkGetInstanceProcAddr)dlsym(c->library, "vkGetInstanceProcAddr");
    return c->gipa != nullptr;
}
#endif

static bool host_has(const VkExtensionProperties *list, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; i++)
        if (!strcmp(list[i].extensionName, name))
            return true;
    return false;
}

static bool protocol_has(const char *name)
{
    for (const char *const *e = mvk_supported_extensions; *e; e++)
        if (!strcmp(*e, name))
            return true;
    return false;
}

/* the instance extensions of the host the protocol carries: (u32 count, then names). */
static void instance_extensions(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkEncoder *e = mvk_reply_begin(call);
    if (!load_library(c)) {
        mvk_put_u32(e, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
        mvk_reply_end(call);
        return;
    }
    PFN_vkEnumerateInstanceExtensionProperties enumerate =
        (PFN_vkEnumerateInstanceExtensionProperties)c->gipa(nullptr, "vkEnumerateInstanceExtensionProperties");
    PFN_vkEnumerateInstanceVersion version = (PFN_vkEnumerateInstanceVersion)c->gipa(nullptr, "vkEnumerateInstanceVersion");
    uint32_t count = 0, api = VK_API_VERSION_1_0;
    enumerate(nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    enumerate(nullptr, &count, list);
    if (version)
        version(&api);
    mvk_put_u32(e, (uint32_t)VK_SUCCESS);
    mvk_put_u32(e, api);
    /* the guest's window system stands on the host's surfaces. */
    static const VkExtensionProperties wsi[] = {
        {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_SURFACE_SPEC_VERSION},
        {"VK_KHR_win32_surface", 6},
        {VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, VK_KHR_GET_SURFACE_CAPABILITIES_2_SPEC_VERSION},
        {VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME, VK_EXT_SWAPCHAIN_COLOR_SPACE_SPEC_VERSION},
    };
    uint32_t wsi_count = host_has(list, count, VK_KHR_SURFACE_EXTENSION_NAME) ? 3 : 0;
    if (wsi_count && host_has(list, count, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
        wsi_count++;
    uint32_t n = wsi_count;
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName))
            n++;
    mvk_put_u32(e, n);
    for (uint32_t i = 0; i < wsi_count; i++)
        mvk_put_bytes(e, &wsi[i], sizeof(wsi[i]));
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName))
            mvk_put_bytes(e, &list[i], sizeof(list[i]));
    free(list);
    mvk_reply_end(call);
}

/* ------------------------------------------------------------------ shared instances. */

/* zero request ids so equivalent requests from different processes compare equal with memcmp. */
typedef struct Request {
    uint8_t *bytes;
    size_t size;
} Request;

static void request_free(Request *r)
{
    free(r->bytes);
    *r = (Request){};
}

static bool request_same(const Request *a, const Request *b)
{
    return a->size && a->size == b->size && !memcmp(a->bytes, b->bytes, a->size);
}

/* a copy of the call's payload with the 64 bit ids at the offsets zeroed. */
static bool request_make(Request *r, const MvkDecoder *d, const size_t *ids, size_t count)
{
    size_t size = (size_t)(d->end - d->start);
    uint8_t *bytes = size ? malloc(size) : nullptr;
    if (!bytes)
        return false;
    memcpy(bytes, d->start, size);
    for (size_t i = 0; i < count; i++) {
        if (ids[i] > size || size - ids[i] < 8) {
            free(bytes);
            return false;
        }
        memset(bytes + ids[i], 0, 8);
    }
    r->bytes = bytes;
    r->size = size;
    return true;
}

static bool request_copy(Request *to, const Request *from)
{
    to->bytes = malloc(from->size ? from->size : 1);
    if (!to->bytes)
        return false;
    memcpy(to->bytes, from->bytes, from->size);
    to->size = from->size;
    return true;
}

/*
 * connections with identical requests share an instance, allowing them to reuse spare devices created on it.
 * the last connection destroys the instance unless a spare keeps it alive until machine shutdown.
 */
#define SPARES_MAX 2

/* a device made ahead, with what the host keeps of it and the request it was made for. */
typedef struct Spare {
    MvkConnection *shell;
    Request key;
    uint64_t made; /* when, in the host's nanoseconds. */
} Spare;

typedef struct HostInstance {
    struct HostInstance *next;
    Request key;
    uint32_t refs;
    bool presented; /* made a surface of a window, see instance_release. */
    MvkConnection base; /* the library, the instance and its commands, never a device. */
    /* the extensions the host has, and the ones and the version the instance was made with, see instance_covers. */
    VkExtensionProperties *offered, *enabled;
    uint32_t offered_count, enabled_count;
    uint32_t api_version;
    Spare spares[SPARES_MAX];
} HostInstance;

static HostInstance *g_instances;
static pthread_mutex_t g_instance_lock = PTHREAD_MUTEX_INITIALIZER;

void mime_gpu_teardown_enter(void);
void mime_gpu_teardown_leave(void);
static void spare_destroy(HostInstance *hi);

/* creates an instance with only available host layers and extensions. */
/* the version an instance is asked for, without its patch: none named is vulkan 1.0. */
static uint32_t requested_api(const VkInstanceCreateInfo *info)
{
    uint32_t version = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : 0;
    return version ? VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), 0)
                   : VK_API_VERSION_1_0;
}

static HostInstance *instance_make(VkInstanceCreateInfo info, MvkDecoder *d, VkResult *result)
{
    *result = VK_ERROR_INITIALIZATION_FAILED;
    HostInstance *hi = calloc(1, sizeof(*hi));
    if (!hi) {
        *result = VK_ERROR_OUT_OF_HOST_MEMORY;
        return nullptr;
    }
    MvkConnection *b = &hi->base;
    if (!load_library(b)) {
        free(hi);
        return nullptr;
    }
    PFN_vkEnumerateInstanceExtensionProperties enumerate =
        (PFN_vkEnumerateInstanceExtensionProperties)b->gipa(nullptr, "vkEnumerateInstanceExtensionProperties");
    uint32_t count = 0;
    VkResult queried = enumerate ? enumerate(nullptr, &count, nullptr) : VK_ERROR_INITIALIZATION_FAILED;
    VkExtensionProperties *list = queried == VK_SUCCESS ? calloc(count ? count : 1, sizeof(*list)) : nullptr;
    const char **names = list ? mvk_alloc(d, sizeof(*names) * count) : nullptr;
    if (!list || (count && !names) || enumerate(nullptr, &count, list) != VK_SUCCESS) {
        if (queried == VK_SUCCESS)
            *result = list && names ? VK_ERROR_INITIALIZATION_FAILED : VK_ERROR_OUT_OF_HOST_MEMORY;
        dlclose(b->library);
        free(list);
        free(hi);
        return nullptr;
    }
    /* A ring is shared by the ICD and DXGI. Provision the host instance for
     * either client before binding any physical devices to it. */
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    if (info.pApplicationInfo)
        app = *info.pApplicationInfo;
    PFN_vkEnumerateInstanceVersion version =
        (PFN_vkEnumerateInstanceVersion)b->gipa(nullptr, "vkEnumerateInstanceVersion");
    uint32_t api = VK_API_VERSION_1_0;
    if (version && version(&api) != VK_SUCCESS)
        api = VK_API_VERSION_1_0;
    uint32_t requested = requested_api(&info);
    app.apiVersion = api > VK_API_VERSION_1_4 ? VK_API_VERSION_1_4 : api;
    info.pApplicationInfo = &app;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        const char *name = list[i].extensionName;
        bool enabled = protocol_has(name);
        for (const char *const *x = mvk_wsi_instance_extensions; !enabled && *x; x++)
            enabled = !strcmp(name, *x);
        if (enabled)
            names[n++] = name;
    }
    info.enabledLayerCount = 0;
    info.ppEnabledLayerNames = nullptr;
    info.enabledExtensionCount = n;
    info.ppEnabledExtensionNames = names;
    hi->offered = list;
    hi->offered_count = count;
    hi->enabled = calloc(n ? n : 1, sizeof(*hi->enabled));
    for (uint32_t i = 0; hi->enabled && i < n; i++)
        snprintf(hi->enabled[i].extensionName, sizeof(hi->enabled[i].extensionName), "%s", names[i]);
    hi->enabled_count = hi->enabled ? n : 0;
    hi->api_version = requested_api(&info);
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)b->gipa(nullptr, "vkCreateInstance");
    if (requested > hi->api_version)
        *result = VK_ERROR_INCOMPATIBLE_DRIVER;
    else if (!hi->enabled)
        *result = VK_ERROR_OUT_OF_HOST_MEMORY;
    else if (create)
        *result = create(&info, nullptr, &b->instance);
    if (*result != VK_SUCCESS) {
        dlclose(b->library);
        free(hi->offered);
        free(hi->enabled);
        free(hi);
        return nullptr;
    }
    mvk_load_dispatch(&b->fn, b->gipa, b->instance, nullptr, nullptr);
    mvk_budget_hook(b, nullptr);
    hi->refs = 1;
    return hi;
}

/* acquires a reference to an existing matching instance or creates one. */
static HostInstance *instance_hold(Request *key, VkInstanceCreateInfo info, MvkDecoder *d, VkResult *result)
{
    pthread_mutex_lock(&g_instance_lock);
    for (HostInstance *hi = g_instances; hi; hi = hi->next) {
        if (request_same(&hi->key, key)) {
            hi->refs++;
            pthread_mutex_unlock(&g_instance_lock);
            *result = VK_SUCCESS;
            return hi;
        }
    }
    HostInstance *hi = instance_make(info, d, result);
    if (hi) {
        hi->key = *key;
        *key = (Request){};
        hi->next = g_instances;
        g_instances = hi;
    }
    pthread_mutex_unlock(&g_instance_lock);
    return hi;
}

void mvk_instance_presented(MvkConnection *c)
{
    pthread_mutex_lock(&g_instance_lock);
    if (c->host_instance)
        c->host_instance->presented = true;
    pthread_mutex_unlock(&g_instance_lock);
}

static void instance_release(HostInstance *hi)
{
    pthread_mutex_lock(&g_instance_lock);
    bool last = --hi->refs == 0;
    /*
     * the NVIDIA driver keeps its entry points of libwayland-client in one table for the process, and clears it when
     * an instance that made a swapchain on a Wayland surface goes: the next acquire or present of any other instance
     * then calls through null. an instance that presented stays, for the next request like its own.
     */
    bool kept = last && hi->presented;
    if (last && !kept)
        for (HostInstance **link = &g_instances; *link; link = &(*link)->next)
            if (*link == hi) {
                *link = hi->next;
                break;
            }
    pthread_mutex_unlock(&g_instance_lock);
    if (!last)
        return;
    spare_destroy(hi);
    if (kept)
        return;
    mime_gpu_teardown_enter();
    hi->base.fn.vkDestroyInstance(hi->base.instance, nullptr);
    mime_gpu_teardown_leave();
    dlclose(hi->base.library);
    request_free(&hi->key);
    free(hi->offered);
    free(hi->enabled);
    free(hi);
}

/*
 * whether the instance has the version and every extension a request names, leaving out the extensions the host lacks
 * as instance_make does.
 */
static bool instance_covers(const HostInstance *hi, const VkInstanceCreateInfo *info)
{
    if (requested_api(info) > hi->api_version)
        return false;
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++)
        if (host_has(hi->offered, hi->offered_count, info->ppEnabledExtensionNames[i]) &&
            !host_has(hi->enabled, hi->enabled_count, info->ppEnabledExtensionNames[i]))
            return false;
    return true;
}

static void create_instance(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkInstanceCreateInfo info;
    mvk_get_VkInstanceCreateInfo(d, &info);
    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (!d->error && c->instance) {
        /*
         * a process has one host instance. another instance of the guest is that one too, as the one a program
         * makes after dxgi made its own to list the adapters, or after it destroyed its first. the first one stays
         * for the life of the connection, with the physical devices and the device bound to it, so a request it
         * does not cover is refused as a driver refuses a version it lacks.
         */
        if (c->host_instance && instance_covers(c->host_instance, &info)) {
            bind(c, id, (uint64_t)(uintptr_t)c->instance);
            result = VK_SUCCESS;
        } else if (c->host_instance) {
            result = VK_ERROR_INCOMPATIBLE_DRIVER;
        }
    } else if (!d->error && load_library(c)) {
        Request key = {};
        static const size_t id_at = 0;
        request_make(&key, d, &id_at, 1);
        HostInstance *hi = instance_hold(&key, info, d, &result);
        request_free(&key);
        if (hi) {
            c->host_instance = hi;
            c->instance = hi->base.instance;
            c->fn = hi->base.fn;
            bind(c, id, (uint64_t)(uintptr_t)c->instance);
        }
    }
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

/*
 * whether devices take video memory the driver may page out, as WDDM does. without it NVIDIA moves system memory the
 * cpu does not map into video memory for programs its profiles name by engine, until the gpu is full to the last page
 * and no process can make a device. a device of such a program without pageable memory turns that on for the whole
 * process, so every device takes it. the budget places that memory within its margin instead.
 */
static bool has_pageable(MvkConnection *c, VkPhysicalDevice physical, const VkExtensionProperties *list, uint32_t count)
{
    if (!host_has(list, count, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME) ||
        !host_has(list, count, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME))
        return false;
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 supported = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &pageable};
    c->fn.vkGetPhysicalDeviceFeatures2(physical, &supported);
    return pageable.pageableDeviceLocalMemory;
}

/* creates a temporary device to query which memory types can import host memory for guest mappings. */
static uint32_t probe_importable_types(MvkConnection *c, VkPhysicalDevice physical)
{
    uint32_t count = 0;
    c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list);
    bool has = host_has(list, count, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    free(list);
    if (!has)
        return 0;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &priority};
    const char *ext = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &queue, 0, nullptr, 1, &ext, nullptr};
    VkDevice device;
    if (c->fn.vkCreateDevice(physical, &info, nullptr, &device) != VK_SUCCESS)
        return 0;
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
    PFN_vkGetMemoryHostPointerPropertiesEXT props =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)gdpa(device, "vkGetMemoryHostPointerPropertiesEXT");
    PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)gdpa(device, "vkDestroyDevice");
    uint32_t bits = 0;
    void *probe = aligned_alloc(65536, 65536);
    VkMemoryHostPointerPropertiesEXT out = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (probe && props &&
        props(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, probe, &out) == VK_SUCCESS)
        bits = out.memoryTypeBits;
    free(probe);
    destroy(device, nullptr);
    return bits;
}

/*
 * cache importable memory types by device and driver for the process lifetime; creating a query device takes
 * 70 ms.
 */
static struct {
    uint32_t vendor, device, driver;
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    char uuids[2 * VK_UUID_SIZE * 2 + 1]; /* the device's and the driver's, in hex. */
    uint32_t bits;
} g_importable[8];
static uint32_t g_importable_count;
static pthread_mutex_t g_importable_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * persist the result to avoid 70 ms of driver work ahead of the first program at each start. the cache key
 * includes device and driver names, versions and UUIDs, so updates cannot reuse old results. ignore malformed
 * lines and only append to the file.
 */
#define IMPORT_CACHE_NAME "vulkan-import-cache"
#define IMPORT_CACHE_HEADER "mime vulkan import cache 1"

static void import_cache_path(char *out, size_t size)
{
    const MimePaths *paths = mime_daemon_paths();
    snprintf(out, size, "%s/%s", paths ? paths->cache : "", IMPORT_CACHE_NAME);
}

static void import_uuids(MvkConnection *c, VkPhysicalDevice physical, char out[2 * VK_UUID_SIZE * 2 + 1])
{
    out[0] = 0;
    if (!c->fn.vkGetPhysicalDeviceProperties2)
        return;
    VkPhysicalDeviceIDProperties id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    c->fn.vkGetPhysicalDeviceProperties2(physical, &props);
    for (uint32_t i = 0; i < VK_UUID_SIZE; i++)
        snprintf(out + i * 2, 3, "%02x", id.deviceUUID[i]);
    for (uint32_t i = 0; i < VK_UUID_SIZE; i++)
        snprintf(out + (VK_UUID_SIZE + i) * 2, 3, "%02x", id.driverUUID[i]);
}

/* the lines of the file that name this device, with the lock held. */
static bool import_cache_find(const VkPhysicalDeviceProperties *props, const char *uuids, uint32_t *bits)
{
    char path[MIME_PATH_MAX];
    import_cache_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char line[512];
    bool found = false, valid = fgets(line, sizeof(line), f) && !strncmp(line, IMPORT_CACHE_HEADER, strlen(IMPORT_CACHE_HEADER));
    while (valid && fgets(line, sizeof(line), f)) {
        unsigned vendor, device, driver, mask;
        char uuid_text[2 * VK_UUID_SIZE * 2 + 8];
        int name_at = 0;
        if (sscanf(line, "%x %x %x %64s %x %n", &vendor, &device, &driver, uuid_text, &mask, &name_at) < 5 || !name_at)
            continue;
        char *name = line + name_at;
        name[strcspn(name, "\n")] = 0;
        if (vendor == props->vendorID && device == props->deviceID && driver == props->driverVersion &&
            !strcmp(uuid_text, uuids[0] ? uuids : "-") && !strcmp(name, props->deviceName)) {
            *bits = mask;
            found = true;
        }
    }
    fclose(f);
    return found;
}

static void import_cache_add(const VkPhysicalDeviceProperties *props, const char *uuids, uint32_t bits)
{
    char path[MIME_PATH_MAX];
    import_cache_path(path, sizeof(path));
    bool fresh = access(path, F_OK) != 0;
    FILE *f = fopen(path, "a");
    if (!f)
        return;
    if (fresh)
        fprintf(f, "%s\n", IMPORT_CACHE_HEADER);
    fprintf(f, "%x %x %x %s %x %s\n", props->vendorID, props->deviceID, props->driverVersion, uuids[0] ? uuids : "-", bits,
            props->deviceName);
    fclose(f);
}

static uint32_t importable_types(MvkConnection *c, VkPhysicalDevice physical)
{
    VkPhysicalDeviceProperties props;
    c->fn.vkGetPhysicalDeviceProperties(physical, &props);
    char uuids[2 * VK_UUID_SIZE * 2 + 1];
    import_uuids(c, physical, uuids);
    pthread_mutex_lock(&g_importable_lock);
    for (uint32_t i = 0; i < g_importable_count; i++) {
        if (g_importable[i].vendor == props.vendorID && g_importable[i].device == props.deviceID &&
            g_importable[i].driver == props.driverVersion && !strcmp(g_importable[i].name, props.deviceName) &&
            !strcmp(g_importable[i].uuids, uuids)) {
            uint32_t bits = g_importable[i].bits;
            pthread_mutex_unlock(&g_importable_lock);
            return bits;
        }
    }
    uint32_t bits = 0;
    bool known = import_cache_find(&props, uuids, &bits);
    pthread_mutex_unlock(&g_importable_lock);
    if (!known) {
        bits = probe_importable_types(c, physical);
        pthread_mutex_lock(&g_importable_lock);
        import_cache_add(&props, uuids, bits);
    } else {
        pthread_mutex_lock(&g_importable_lock);
    }
    if (g_importable_count < sizeof(g_importable) / sizeof(g_importable[0])) {
        g_importable[g_importable_count].vendor = props.vendorID;
        g_importable[g_importable_count].device = props.deviceID;
        g_importable[g_importable_count].driver = props.driverVersion;
        snprintf(g_importable[g_importable_count].name, sizeof(g_importable[0].name), "%s", props.deviceName);
        snprintf(g_importable[g_importable_count].uuids, sizeof(g_importable[0].uuids), "%s", uuids);
        g_importable[g_importable_count++].bits = bits;
    }
    pthread_mutex_unlock(&g_importable_lock);
    return bits;
}

#ifdef __linux__
static const char *const placed_extensions[] = {
    VK_KHR_MAP_MEMORY_2_EXTENSION_NAME, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME,
};

static bool placed_supported(const VkExtensionProperties *list, uint32_t count)
{
    for (size_t i = 0; i < sizeof(placed_extensions) / sizeof(*placed_extensions); i++)
        if (!host_has(list, count, placed_extensions[i]))
            return false;
    return true;
}

/* Probing the instance dispatch alone can give a loader trampoline even for
 * an unsupported device. Enable both extensions on a temporary device and
 * check the actual map and unmap, independently of the guest-RAM import cache. */
static uint32_t probe_vram_types(MvkConnection *c, VkPhysicalDevice physical, uint32_t importable)
{
    if (!c->vm)
        return 0;
    pthread_mutex_lock(&c->vm->window_lock);
    bool split = mime_window_file_size(c->vm) == MIME_WINDOW_VRAM - MIME_WINDOW_BASE;
    pthread_mutex_unlock(&c->vm->window_lock);
    if (!split || !c->gipa || !c->fn.vkGetPhysicalDeviceFeatures2 ||
        !c->fn.vkGetPhysicalDeviceProperties2 || !c->fn.vkGetPhysicalDeviceMemoryProperties ||
        !c->fn.vkEnumerateDeviceExtensionProperties || !c->fn.vkCreateDevice || !c->fn.vkDestroyDevice)
        return 0;
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
    uint32_t count = 0;
    if (!gdpa || c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) != VK_SUCCESS || !count)
        return 0;
    VkExtensionProperties *list = calloc(count, sizeof(*list));
    bool supported = list && c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list) == VK_SUCCESS &&
                     placed_supported(list, count);
    free(list);
    if (!supported)
        return 0;
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &placed};
    c->fn.vkGetPhysicalDeviceFeatures2(physical, &features);
    VkPhysicalDeviceMapMemoryPlacedPropertiesEXT limits = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
    c->fn.vkGetPhysicalDeviceProperties2(physical, &props);
    if (!placed.memoryMapPlaced || !placed.memoryUnmapReserve || !limits.minPlacedMemoryMapAlignment ||
        MIME_WINDOW_ALIGN % limits.minPlacedMemoryMapAlignment != 0 ||
        props.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
        return 0;

    /* Exclude the small host-visible aperture of a non-ReBAR device. */
    VkPhysicalDeviceMemoryProperties memory;
    c->fn.vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    VkDeviceSize largest = 0;
    for (uint32_t i = 0; i < memory.memoryHeapCount; i++)
        if ((memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && memory.memoryHeaps[i].size > largest)
            largest = memory.memoryHeaps[i].size;
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t types = 0;
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        const VkMemoryHeap *heap = &memory.memoryHeaps[memory.memoryTypes[i].heapIndex];
        if (!(importable & (1u << i)) && memory.memoryTypes[i].propertyFlags == wanted &&
            (heap->flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && largest && heap->size == largest)
            types |= 1u << i;
    }
    if (!types)
        return 0;

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &priority};
    placed.memoryMapRangePlaced = VK_FALSE;
    VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &placed, 0, 1, &queue, 0, nullptr,
                               2, placed_extensions, nullptr};
    VkDevice device;
    if (c->fn.vkCreateDevice(physical, &info, nullptr, &device) != VK_SUCCESS)
        return 0;
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        if ((types & (1u << i)) && !mvk_vram_probe(device, gdpa, i)) {
            types = 0;
            break;
        }
    }
    PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)gdpa(device, "vkDestroyDevice");
    if (!destroy) {
        destroy = c->fn.vkDestroyDevice;
        types = 0;
    }
    destroy(device, nullptr);
    return types;
}

static uint32_t device_vram_types(MvkConnection *c, VkPhysicalDevice physical)
{
    for (uint32_t i = 0; i < MAX_PHYSICAL_DEVICES; i++)
        if (c->vram_caps[i].physical == physical)
            return c->vram_caps[i].types;
    return 0;
}
#endif

/* The original import masks and boot indices precede the placed-memory masks. */
static uint32_t gpu_list(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, MimeBootGpu *gpus,
                         VkPhysicalDevice *physical, uint32_t max);
static bool boot_gpu_matches(MvkConnection *c, uint32_t index, const MimeBootGpu *live);

static void physical_devices(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint32_t want = mvk_get_u32(d);
    uint64_t ids[MAX_PHYSICAL_DEVICES];
    for (uint32_t i = 0; i < want && i < MAX_PHYSICAL_DEVICES; i++)
        ids[i] = mvk_get_u64(d);
    MvkEncoder *e = mvk_reply_begin(call);
    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES];
    uint32_t count = MAX_PHYSICAL_DEVICES;
    VkResult result = c->instance ? c->fn.vkEnumeratePhysicalDevices(c->instance, &count, devices)
                                  : VK_ERROR_INITIALIZATION_FAILED;
    if (result < 0)
        count = 0;
    if (count > want)
        count = want;
    for (uint32_t i = 0; i < count; i++)
        bind(c, ids[i], (uint64_t)(uintptr_t)devices[i]);
    mvk_put_u32(e, (uint32_t)(result < 0 ? result : VK_SUCCESS));
    mvk_put_u32(e, count);
    uint32_t importable[MAX_PHYSICAL_DEVICES];
    for (uint32_t i = 0; i < count; i++) {
        importable[i] = importable_types(c, devices[i]);
        mvk_put_u32(e, importable[i]);
    }
    if (count) {
        MimeBootGpu gpus[MIME_BOOT_GPUS];
        VkPhysicalDevice physical[MIME_BOOT_GPUS];
        uint32_t boot = gpu_list(c->gipa, c->instance, gpus, physical, MIME_BOOT_GPUS);
        for (uint32_t i = 0; i < count; i++) {
            uint32_t index = 0;
            while (index < boot && (physical[index] != devices[i] || !boot_gpu_matches(c, index, &gpus[index])))
                index++;
            mvk_put_u32(e, index < boot ? index : UINT32_MAX);
        }
    }
#ifdef __linux__
    memset(c->vram_caps, 0, sizeof(c->vram_caps));
#endif
    for (uint32_t i = 0; i < count; i++) {
        uint32_t types = 0;
#ifdef __linux__
        types = probe_vram_types(c, devices[i], importable[i]);
        c->vram_caps[i].physical = devices[i];
        c->vram_caps[i].types = types;
#endif
        mvk_put_u32(e, types);
    }
    mvk_reply_end(call);
}

static void device_extensions(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkPhysicalDevice physical = (VkPhysicalDevice)mvk_get_handle(d, 1);
    MvkEncoder *e = mvk_reply_begin(call);
    uint32_t count = 0;
    if (!physical || c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) < 0) {
        mvk_put_u32(e, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
        mvk_reply_end(call);
        return;
    }
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list);
    mvk_put_u32(e, (uint32_t)VK_SUCCESS);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName) || mvk_wsi_device_extension(list[i].extensionName))
            n++;
    /* the guest sees one video extension; the host manages device requirements and codec details. */
    bool video = mvk_video_offered(c, physical);
    mvk_put_u32(e, n + (video ? 1 : 0));
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName) || mvk_wsi_device_extension(list[i].extensionName))
            mvk_put_bytes(e, &list[i], sizeof(list[i]));
    if (video) {
        VkExtensionProperties decode = {MVK_VIDEO_DECODE_EXTENSION, 1};
        mvk_put_bytes(e, &decode, sizeof(decode));
    }
    free(list);
    mvk_reply_end(call);
}

/* Imported-buffer driver dispatch is keyed by VkDevice, including prepared
   devices adopted by another connection. See import-buffer.h. */

/*
 * creates the requested device and binds queue ids from d. spare device requests have zero ids, so they bind
 * nothing.
 */
static VkResult device_create(MvkConnection *c, MvkDecoder *d, VkPhysicalDevice physical, uint64_t id,
                              VkDeviceCreateInfo info, uint32_t queues, uint64_t wsi_hint)
{
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (!d->error && physical && !c->device) {
        uint32_t count = 0;
        c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
        VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
        c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list);
        const char **names = mvk_alloc(d, sizeof(char *) * (info.enabledExtensionCount + 32));
        uint32_t n = 0;
        bool video = false;
        for (uint32_t i = 0; i < info.enabledExtensionCount; i++) {
            if (!strcmp(info.ppEnabledExtensionNames[i], MVK_VIDEO_DECODE_EXTENSION))
                video = true;
            else if (host_has(list, count, info.ppEnabledExtensionNames[i]))
                names[n++] = info.ppEnabledExtensionNames[i];
        }
        /* the extensions decoding needs, and the layouts of images decoding keeps. */
        VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR unified_features = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR};
        VkPhysicalDeviceVideoMaintenance1FeaturesKHR maintenance_features = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_MAINTENANCE_1_FEATURES_KHR, &unified_features};
        VkPhysicalDeviceVideoDecodeVP9FeaturesKHR vp9_features = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR, &maintenance_features};
        bool independent = false;
        video = video && mvk_video_offered(c, physical);
        bool unified = false;
        /* the decode queue, which the guest did not ask for. */
        float queue_priority = 1.0f;
        if (video) {
            uint32_t family = mvk_video_queue_family(c, physical);
            bool has_family = family == ~0u;
            for (uint32_t i = 0; i < info.queueCreateInfoCount; i++)
                has_family |= info.pQueueCreateInfos[i].queueFamilyIndex == family;
            if (family == ~0u) {
                video = false;
            } else if (!has_family) {
                VkDeviceQueueCreateInfo *queue_list = mvk_alloc(d, sizeof(*queue_list) * (info.queueCreateInfoCount + 1));
                memcpy(queue_list, info.pQueueCreateInfos, sizeof(*queue_list) * info.queueCreateInfoCount);
                queue_list[info.queueCreateInfoCount] = (VkDeviceQueueCreateInfo){
                    VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &queue_priority};
                info.pQueueCreateInfos = queue_list;
                info.queueCreateInfoCount++;
            }
        }
        uint32_t video_codecs = 0;
        bool has_vp9 = false;
        if (video) {
            const char *video_names[8];
            size_t video_count = mvk_video_extensions(c, physical, video_names, &video_codecs);
            for (size_t i = 0; i < video_count; i++) {
                names[n++] = video_names[i];
                has_vp9 |= !strcmp(video_names[i], VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME);
            }
            if (host_has(list, count, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME)) {
                names[n++] = VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME;
                unified = true;
            }
            if (host_has(list, count, VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME)) {
                names[n++] = VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME;
                independent = true;
            }
        }
        /* a driver that is not fully conformant says so through an extension that must be on. */
        if (host_has(list, count, "VK_KHR_portability_subset")) {
            bool named = false;
            for (uint32_t i = 0; i < n; i++)
                named |= !strcmp(names[i], "VK_KHR_portability_subset");
            if (!named)
                names[n++] = "VK_KHR_portability_subset";
        }
        c->host_import = host_has(list, count, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
        if (c->host_import)
            names[n++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
        /* memory and semaphores that cross to other processes' devices, whether the guest asked or not. */
        if (host_has(list, count, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
            host_has(list, count, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME)) {
            names[n++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
            names[n++] = VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME;
        }
#ifdef __APPLE__
        /* on macOS they cross as Metal textures and shared events, see vkshare.c. */
        if (host_has(list, count, "VK_EXT_external_memory_metal") && host_has(list, count, "VK_EXT_metal_objects")) {
            names[n++] = "VK_EXT_external_memory_metal";
            names[n++] = "VK_EXT_metal_objects";
        }
#endif
        /* the presenter's swapchains, whether the guest presents or not. */
        bool swapchain = false;
        for (uint32_t i = 0; i < n; i++)
            swapchain |= !strcmp(names[i], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        if (!swapchain && host_has(list, count, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            names[n++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
            swapchain = true;
        }
        /* and what describes their frames to a compositor that shows high dynamic range. */
        c->hdr_metadata = host_has(list, count, VK_EXT_HDR_METADATA_EXTENSION_NAME);
        bool metadata = false;
        for (uint32_t i = 0; i < n; i++)
            metadata |= !strcmp(names[i], VK_EXT_HDR_METADATA_EXTENSION_NAME);
        if (c->hdr_metadata && !metadata)
            names[n++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
        /*
         * honor VK_EXT_pageable_device_local_memory when the guest asks for it (or MIME_VK_PAGEABLE=1), instead of
         * forcing it on every device: enabling pageableDeviceLocalMemory adds ~20 ms to NVIDIA vkCreateDevice while
         * budget.c already spills past-budget device-local allocations to system memory at zero device-init cost.
         */
        VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT, nullptr, VK_TRUE};
        const char *force_pageable = getenv("MIME_VK_PAGEABLE");
        bool want_pageable = force_pageable && !strcmp(force_pageable, "1");
        for (const VkBaseInStructure *s = info.pNext; s && !want_pageable; s = s->pNext)
            if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT &&
                ((const VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT *)s)->pageableDeviceLocalMemory)
                want_pageable = true;
        c->pageable = want_pageable && has_pageable(c, physical, list, count);
        if (c->pageable) {
            bool named_pageable = false, named_priority = false;
            for (uint32_t i = 0; i < n; i++) {
                named_pageable |= !strcmp(names[i], VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
                named_priority |= !strcmp(names[i], VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
            }
            if (!named_pageable)
                names[n++] = VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME;
            if (!named_priority)
                names[n++] = VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME;
            bool chained = false;
            for (VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext; s; s = s->pNext)
                if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT) {
                    ((VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT *)s)->pageableDeviceLocalMemory = VK_TRUE;
                    chained = true;
                }
            if (!chained) {
                pageable.pNext = (void *)info.pNext;
                info.pNext = &pageable;
            }
        }
#ifdef __linux__
        uint32_t vram_types = device_vram_types(c, physical);
        VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
        if (vram_types && !placed_supported(list, count))
            vram_types = 0;
        if (vram_types) {
            for (size_t i = 0; i < sizeof(placed_extensions) / sizeof(*placed_extensions); i++) {
                bool found = false;
                for (uint32_t j = 0; j < n; j++)
                    found |= !strcmp(names[j], placed_extensions[i]);
                if (!found)
                    names[n++] = placed_extensions[i];
            }
            VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext;
            while (s && s->sType != placed.sType)
                s = s->pNext;
            VkPhysicalDeviceMapMemoryPlacedFeaturesEXT *p = (VkPhysicalDeviceMapMemoryPlacedFeaturesEXT *)s;
            if (!p) {
                placed.pNext = (void *)info.pNext;
                info.pNext = p = &placed;
            }
            p->memoryMapPlaced = VK_TRUE;
            p->memoryUnmapReserve = VK_TRUE;
        }
#endif
        bool timeline_extension = host_has(list, count, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        bool gpl_supported = host_has(list, count, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) &&
                             host_has(list, count, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
        VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl_features = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
        bool enable_gpl = false;
        if (gpl_supported) {
            VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gpl_query = {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
            VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &gpl_query};
            c->fn.vkGetPhysicalDeviceFeatures2(physical, &f2);
            VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gpl_props = {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &gpl_props};
            c->fn.vkGetPhysicalDeviceProperties2(physical, &p2);
            if (gpl_query.graphicsPipelineLibrary && gpl_props.graphicsPipelineLibraryFastLinking) {
                bool has_pl = false, has_gpl = false;
                for (uint32_t i = 0; i < n; i++) {
                    has_pl |= !strcmp(names[i], VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
                    has_gpl |= !strcmp(names[i], VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
                }
                if (!has_pl)
                    names[n++] = VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME;
                if (!has_gpl)
                    names[n++] = VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME;
                bool chained_gpl = false;
                for (VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext; s; s = s->pNext)
                    if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT) {
                        ((VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT *)s)->graphicsPipelineLibrary = VK_TRUE;
                        chained_gpl = true;
                    }
                if (!chained_gpl) {
                    gpl_features.graphicsPipelineLibrary = VK_TRUE;
                    gpl_features.pNext = (void *)info.pNext;
                    info.pNext = &gpl_features;
                }
                enable_gpl = true;
            }
        }
        free(list);
        info.enabledLayerCount = 0;
        /* timeline semaphores hand presents to the presenting thread: on whenever the GPU has them. */
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceFeatures2 query = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
        c->fn.vkGetPhysicalDeviceFeatures2(physical, &query);
        bool named = false;
        for (VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext; s && timeline.timelineSemaphore; s = s->pNext) {
            if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
                ((VkPhysicalDeviceVulkan12Features *)s)->timelineSemaphore = VK_TRUE;
                named = true;
            } else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
                ((VkPhysicalDeviceTimelineSemaphoreFeatures *)s)->timelineSemaphore = VK_TRUE;
                named = true;
            }
        }
        if (timeline.timelineSemaphore && !named) {
            timeline.pNext = (void *)info.pNext;
            info.pNext = &timeline;
        }
        /* an instance older than vulkan 1.2 has their commands by the extension's names alone. */
        if (timeline.timelineSemaphore && timeline_extension) {
            bool has = false;
            for (uint32_t i = 0; i < n; i++)
                has |= !strcmp(names[i], VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
            if (!has)
                names[n++] = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
        }
        info.enabledExtensionCount = n;
        info.ppEnabledExtensionNames = names;
        if (video) {
            vp9_features.pNext = &maintenance_features;
            VkPhysicalDeviceFeatures2 supported = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &vp9_features};
            c->fn.vkGetPhysicalDeviceFeatures2(physical, &supported);
            unified = unified && unified_features.unifiedImageLayouts && unified_features.unifiedImageLayoutsVideo;
            independent = independent && maintenance_features.videoMaintenance1;
            for (uint32_t i = 0; i < n; i++)
                if ((!unified && !strcmp(names[i], VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME)) ||
                    (!independent && !strcmp(names[i], VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME)))
                    names[i--] = names[--n];
            /* retains only features supported by the GPU. */
            unified_features.pNext = (void *)info.pNext;
            maintenance_features.pNext = unified ? (void *)&unified_features : (void *)info.pNext;
            vp9_features.pNext = independent ? (void *)&maintenance_features : maintenance_features.pNext;
            info.pNext = has_vp9 ? (void *)&vp9_features : vp9_features.pNext;
            info.enabledExtensionCount = n;
        }
        VkQueue fifo = VK_NULL_HANDLE;
        if (!d->error) {
            bool present = swapchain && timeline.timelineSemaphore;
            result = present && wsi_hint == MVK_D3D12_PRESENT_HINT
                ? MvkCreateDeviceWithD12Present(c, physical, &info)
                : MvkCreateDeviceWithFifo(c, physical, &info, present && wsi_hint == MVK_D3D11_FIFO_HINT, &fifo);
        }
        if (result == VK_SUCCESS) {
            c->physical_device = physical;
            PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
            mvk_load_dispatch(&c->fn, c->gipa, c->instance, gdpa, c->device);
            c->timelines = timeline.timelineSemaphore && c->fn.vkWaitSemaphores && c->fn.vkSignalSemaphore &&
                           c->fn.vkGetSemaphoreCounterValue;
            c->gpl = enable_gpl;
            mvk_budget_hook(c, &info);
            dump_hook(c);
            if (c->host_import && c->fn.vkCreateBuffer) {
                if (!mime_import_buffer_register(c->device, c->fn.vkCreateBuffer)) {
                    mvk_budget_forget(c->device);
                    MvkDeviceGuard destroy = MvkDeviceEnter(c);
                    c->fn.vkDestroyDevice(c->device, nullptr);
                    MvkDeviceLeave(&destroy);
                    c->device = VK_NULL_HANDLE;
                    c->physical_device = VK_NULL_HANDLE;
                    if (c->queue_sync) {
                        c->queue_sync->present_queue = VK_NULL_HANDLE;
                        c->queue_sync->d12_present_queue = VK_NULL_HANDLE;
                    }
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                c->fn.vkCreateBuffer = mime_import_buffer_create;
            }
#ifdef __linux__
            if (vram_types)
                mvk_vram_enable(c, vram_types);
#endif
            mvk_share_device_created(c);
            if (video)
                mvk_video_device_created(c, gdpa, unified, independent, video_codecs);
            bind(c, id, (uint64_t)(uintptr_t)c->device);
            VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &host};
            c->fn.vkGetPhysicalDeviceProperties2(physical, &props);
            c->import_alignment = host.minImportedHostPointerAlignment ? host.minImportedHostPointerAlignment : 4096;
            for (uint32_t i = 0; i < queues; i++) {
                uint32_t family = mvk_get_u32(d), index = mvk_get_u32(d);
                uint64_t qid = mvk_get_u64(d);
                VkQueue q = VK_NULL_HANDLE;
                c->fn.vkGetDeviceQueue(c->device, family, index, &q);
                bind(c, qid, (uint64_t)(uintptr_t)q);
                if (q && c->queue_count < sizeof(c->queues) / sizeof(c->queues[0]))
                    c->queues[c->queue_count++] = (typeof(c->queues[0])){q, family};
            }
            if (fifo && c->timelines && c->queue_count == 1 && fifo != c->queues[0].queue) {
                c->queue_sync->fifo_queue = fifo;
                mime_info("vulkan: DX11 FIFO queue reserved conn=%u family=%u visible=%u render=%p native=%p",
                          c->index, c->queues[0].family, c->queue_count, (void *)c->queues[0].queue, (void *)fifo);
            }
            if (c->queue_sync && c->queue_sync->d12_present_queue)
                mime_info("vulkan: DX12 presentation queue reserved conn=%u family=%u visible=%u",
                          c->index, info.pQueueCreateInfos[0].queueFamilyIndex, c->queue_count);
        }
    }
    return result;
}

/* ------------------------------------------------------------------ the spare device. */

/*
 * device creation costs a browser GPU process 78 ms with one queue. save requests on disk and pre-create
 * devices for the last two requests when the driver loads, using their shared instances. reuse requires
 * identical extensions, features and queues. replenish a spare after use and destroy unused spares at
 * shutdown.
 */
#define LEARNED_MAX 4
#define LEARNED_NAME "vulkan-device-requests"
#define LEARNED_HEADER "mime vulkan device requests 1"
#define UUID_TEXT (2 * VK_UUID_SIZE * 2 + 1)
#define REFILL_DELAY_NS 1500000000ull
#define SPARE_IDLE_NS 600000000000ull /* release idle spares after this interval so they do not keep the GPU awake. */
#define FILL_ARENA (1u << 20)

typedef struct Learned {
    char uuids[UUID_TEXT];
    Request instance, device;
} Learned;

static Learned g_learned[LEARNED_MAX]; /* the most recent first. */
static unsigned g_learned_count;
static bool g_learned_dirty;
static pthread_mutex_t g_learned_lock = PTHREAD_MUTEX_INITIALIZER;

static void learned_path(char *out, size_t size)
{
    const MimePaths *paths = mime_daemon_paths();
    snprintf(out, size, "%s/%s", paths ? paths->cache : "", LEARNED_NAME);
}

static bool hex_get(const char *text, Request *r)
{
    size_t digits = strlen(text);
    if (!digits || digits % 2)
        return false;
    r->bytes = malloc(digits / 2);
    if (!r->bytes)
        return false;
    for (size_t i = 0; i < digits / 2; i++) {
        unsigned byte;
        if (sscanf(text + i * 2, "%2x", &byte) != 1) {
            request_free(r);
            return false;
        }
        r->bytes[i] = (uint8_t)byte;
    }
    r->size = digits / 2;
    return true;
}

/* ignore malformed lines and files with a different format. */
static void learned_load(void)
{
    char path[MIME_PATH_MAX];
    learned_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char *line = nullptr;
    size_t capacity = 0;
    bool valid = getline(&line, &capacity, f) > 0 && !strncmp(line, LEARNED_HEADER, strlen(LEARNED_HEADER));
    pthread_mutex_lock(&g_learned_lock);
    while (valid && g_learned_count < LEARNED_MAX && getline(&line, &capacity, f) > 0) {
        char *save = nullptr;
        char *uuids = strtok_r(line, " \n", &save), *instance = strtok_r(nullptr, " \n", &save),
             *device = strtok_r(nullptr, " \n", &save);
        Learned l = {};
        if (!uuids || !instance || !device || strlen(uuids) >= sizeof(l.uuids))
            continue;
        strcpy(l.uuids, uuids);
        if (!hex_get(instance, &l.instance))
            continue;
        if (!hex_get(device, &l.device)) {
            request_free(&l.instance);
            continue;
        }
        g_learned[g_learned_count++] = l;
    }
    pthread_mutex_unlock(&g_learned_lock);
    free(line);
    fclose(f);
}

static void hex_put(FILE *f, const Request *r)
{
    for (size_t i = 0; i < r->size; i++)
        fprintf(f, "%02x", r->bytes[i]);
}

/* write a replacement file and rename it atomically to preserve complete data on interruption. */
static void learned_save(void)
{
    pthread_mutex_lock(&g_learned_lock);
    if (g_learned_dirty) {
        g_learned_dirty = false;
        char path[MIME_PATH_MAX], aside[MIME_PATH_MAX + 8];
        learned_path(path, sizeof(path));
        snprintf(aside, sizeof(aside), "%s.new", path);
        FILE *f = fopen(aside, "w");
        if (f) {
            fprintf(f, "%s\n", LEARNED_HEADER);
            for (unsigned i = 0; i < g_learned_count; i++) {
                fprintf(f, "%s ", g_learned[i].uuids);
                hex_put(f, &g_learned[i].instance);
                fputc(' ', f);
                hex_put(f, &g_learned[i].device);
                fputc('\n', f);
            }
            if (fclose(f) == 0)
                rename(aside, path);
            else
                unlink(aside);
        }
    }
    pthread_mutex_unlock(&g_learned_lock);
}

/* moves the latest successful device request to the front. */
static void learned_note(const char *uuids, const Request *instance, const Request *device)
{
    pthread_mutex_lock(&g_learned_lock);
    unsigned at = 0;
    bool found = false;
    for (unsigned i = 0; i < g_learned_count && !found; i++) {
        found = !strcmp(g_learned[i].uuids, uuids) && request_same(&g_learned[i].instance, instance) &&
                request_same(&g_learned[i].device, device);
        at = i;
    }
    if (found && at == 0) {
        pthread_mutex_unlock(&g_learned_lock);
        return;
    }
    Learned l = {};
    if (found) {
        l = g_learned[at];
    } else {
        snprintf(l.uuids, sizeof(l.uuids), "%s", uuids);
        if (!request_copy(&l.instance, instance) || !request_copy(&l.device, device)) {
            request_free(&l.instance);
            request_free(&l.device);
            pthread_mutex_unlock(&g_learned_lock);
            return;
        }
        if (g_learned_count == LEARNED_MAX) {
            request_free(&g_learned[LEARNED_MAX - 1].instance);
            request_free(&g_learned[LEARNED_MAX - 1].device);
            at = LEARNED_MAX - 1;
        } else {
            at = g_learned_count++;
        }
    }
    memmove(&g_learned[1], &g_learned[0], at * sizeof(g_learned[0]));
    g_learned[0] = l;
    g_learned_dirty = true;
    pthread_mutex_unlock(&g_learned_lock);
}

static uint32_t g_shells_destroyed;

static void shell_destroy(MvkConnection *s)
{
    __atomic_fetch_add(&g_shells_destroyed, 1, __ATOMIC_RELAXED);
    MvkDeviceGuard idle = MvkDeviceEnter(s);
    s->fn.vkDeviceWaitIdle(s->device);
    MvkDeviceLeave(&idle);
    mvk_video_close(s);
    mime_gpu_teardown_enter();
    mvk_budget_forget(s->device);
    mime_import_buffer_forget(s->device);
    MvkDeviceGuard destroy = MvkDeviceEnter(s);
    s->fn.vkDestroyDevice(s->device, nullptr);
    MvkDeviceLeave(&destroy);
    mime_gpu_teardown_leave();
    MvkQueueSyncDestroy(s);
    free(s);
}

static void spare_destroy(HostInstance *hi)
{
    MvkConnection *doomed[SPARES_MAX];
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++) {
        doomed[i] = hi->spares[i].shell;
        hi->spares[i].shell = nullptr;
        request_free(&hi->spares[i].key);
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++)
        if (doomed[i])
            shell_destroy(doomed[i]);
}

/* shared instances live until shutdown; tracks the device currently being prepared. */
static HostInstance *g_pool[SPARES_MAX];
static bool g_building;
static const Request *g_building_key;
static pthread_cond_t g_spare_made = PTHREAD_COND_INITIALIZER;

static void pool_release(void)
{
    uint32_t before = __atomic_load_n(&g_shells_destroyed, __ATOMIC_RELAXED);
    HostInstance *held[SPARES_MAX];
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++) {
        held[i] = g_pool[i];
        g_pool[i] = nullptr;
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++)
        if (held[i])
            instance_release(held[i]);
    uint32_t left = __atomic_load_n(&g_shells_destroyed, __ATOMIC_RELAXED) - before;
    if (left)
        mime_info("vulkan: %u devices made ahead were not taken and are destroyed with the machine", left);
}

/* finds a spare matching the request and instance, with the lock held. */
static Spare *spare_find(HostInstance *hi, const Request *key)
{
    for (unsigned i = 0; i < SPARES_MAX; i++)
        if (hi->spares[i].shell && request_same(&hi->spares[i].key, key))
            return &hi->spares[i];
    return nullptr;
}

/* takes a matching spare, waiting if its creation is in progress. */
static MvkConnection *spare_take(HostInstance *hi, const Request *key, VkPhysicalDevice physical, uint32_t queues)
{
    struct timespec limit;
    clock_gettime(CLOCK_REALTIME, &limit);
    limit.tv_nsec += 400000000;
    if (limit.tv_nsec >= 1000000000) {
        limit.tv_sec++;
        limit.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&g_instance_lock);
    while (g_building && request_same(g_building_key, key) &&
           pthread_cond_timedwait(&g_spare_made, &g_instance_lock, &limit) == 0)
        ;
    MvkConnection *s = nullptr;
    Spare *spare = spare_find(hi, key);
    if (spare && spare->shell->physical_device == physical && spare->shell->queue_count == queues) {
        s = spare->shell;
        spare->shell = nullptr;
        request_free(&spare->key);
    }
    pthread_mutex_unlock(&g_instance_lock);
    return s;
}

/* binds a spare device and the queue ids from the request. */
static void device_adopt(MvkConnection *c, MvkDecoder *d, uint64_t id, MvkConnection *s, uint32_t queues)
{
    c->device = s->device;
    c->physical_device = s->physical_device;
    c->timelines = s->timelines;
    c->gpl = s->gpl;
    c->host_import = s->host_import;
    c->pageable = s->pageable;
    c->import_alignment = s->import_alignment;
    c->video = s->video;
    c->fn = s->fn;
    bind(c, id, (uint64_t)(uintptr_t)c->device);
    for (uint32_t i = 0; i < queues; i++) {
        mvk_get_u32(d);
        mvk_get_u32(d);
        bind(c, mvk_get_u64(d), (uint64_t)(uintptr_t)s->queues[i].queue);
        c->queues[c->queue_count++] = s->queues[i];
    }
    /* Adopt handles, never pthread lock objects; no spare worker uses them now. */
    MvkQueueSyncDestroy(s);
    free(s);
}

/* normalizes a device request by clearing physical device, device and queue ids. */
static bool device_request(Request *key, const MvkDecoder *d, uint32_t queues)
{
    size_t ids[2 + sizeof(((MvkConnection *)0)->queues) / sizeof(((MvkConnection *)0)->queues[0])];
    size_t n = 0;
    ids[n++] = 0;
    ids[n++] = 8;
    if (queues > sizeof(ids) / sizeof(ids[0]) - 2)
        return false;
    MvkDecoder scan = *d;
    for (uint32_t i = 0; i < queues; i++) {
        mvk_get_u32(&scan);
        mvk_get_u32(&scan);
        mvk_get_u64(&scan);
        ids[n++] = (size_t)(scan.p - 8 - scan.start);
    }
    /* The hint doesn't affect the default device or its existing spare key. */
    MvkDecoder base = *d;
    uint64_t hint = mvk_get_wsi_hint(&scan);
    if (hint == MVK_D3D11_FIFO_HINT || hint == MVK_D3D12_PRESENT_HINT)
        base.end = scan.p;
    return !scan.error && request_make(key, &base, ids, n);
}

static uint64_t presentation_device_hint(MvkConnection *c, const MvkDecoder *d, const VkDeviceCreateInfo *info,
                                          uint32_t queues)
{
    if (!c->queue_sync || !queues || queues > MIME_ARRAY_COUNT(c->queues) || info->queueCreateInfoCount != 1 ||
        !info->pQueueCreateInfos || !mime_ui_vk_layers() || !c->gipa(c->instance, "vkCreateWaylandSurfaceKHR"))
        return 0;
    const VkDeviceQueueCreateInfo *q = info->pQueueCreateInfos;
    if (q->queueCount != queues || q->flags || q->pNext || !q->pQueuePriorities)
        return 0;
    MvkDecoder tail = *d;
    for (uint32_t i = 0; i < queues; i++)
        if (mvk_get_u32(&tail) != q->queueFamilyIndex || mvk_get_u32(&tail) != i || !mvk_get_u64(&tail))
            return 0;
    uint64_t hint = mvk_get_wsi_hint(&tail);
    if (hint == MVK_D3D11_FIFO_HINT && queues == 1 && c->queue_sync->fifo_enabled)
        return hint;
    return hint == MVK_D3D12_PRESENT_HINT && c->queue_sync->present_lock_ready ? hint : 0;
}

static uint64_t realtime_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

static bool g_no_spare;
static pthread_mutex_t g_maker_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_maker_wake = PTHREAD_COND_INITIALIZER;
static uint64_t g_maker_at; /* when the next device is due, in realtime nanoseconds, 0 for none. */
static bool g_maker_stop;
static bool g_maker_quiet; /* defer spare creation until connections are quiet. */
static uint64_t g_vk_busy; /* when a connection last ran a call of the guest, in the host's nanoseconds. */

/*
 * creating a spare can serialize driver work with active devices. a WebGPU page opened one second after the
 * browser waited 70 ms instead of 6 for its device.
 */
#define QUIET_NS 10000000000ull
static uint64_t g_quiet_ns = QUIET_NS; /* overridden by MIME_VK_SPARE_QUIET_MS. */

static bool guest_recently_active(void)
{
  uint64_t busy = __atomic_load_n(&g_vk_busy, __ATOMIC_RELAXED);
  return busy && mime_now_ns() - busy < QUIET_NS;
}

static void maker_request(uint64_t delay, bool quiet)
{
    pthread_mutex_lock(&g_maker_lock);
    uint64_t at = realtime_ns() + delay;
    g_maker_quiet |= quiet;
    if (!g_maker_stop && (!g_maker_at || at < g_maker_at)) {
        g_maker_at = at;
        pthread_cond_signal(&g_maker_wake);
    }
    pthread_mutex_unlock(&g_maker_lock);
}

/* creates a spare for this request and instance unless one already exists. */
static void spare_make_on(const Learned *want, uint8_t *arena)
{
    MvkConnection owner = {};
    MvkDecoder d = {want->instance.bytes, want->instance.bytes, want->instance.bytes + want->instance.size, 0, &owner,
                    arena, 0, FILL_ARENA};
    mvk_get_u64(&d);
    VkInstanceCreateInfo iinfo;
    mvk_get_VkInstanceCreateInfo(&d, &iinfo);
    Request key = {};
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    HostInstance *hi = nullptr;
    if (!d.error && request_copy(&key, &want->instance))
        hi = instance_hold(&key, iinfo, &d, &r);
    request_free(&key);
    if (!hi)
        return;
    /* the machine retains this instance reference for later connections and their spare devices. */
    bool pooled = false, placed = false;
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++)
        pooled |= g_pool[i] == hi;
    for (unsigned i = 0; i < SPARES_MAX && !pooled && !placed; i++) {
        if (!g_pool[i]) {
            g_pool[i] = hi;
            placed = true;
        }
    }
    pthread_mutex_unlock(&g_instance_lock);
    if (!placed)
        instance_release(hi);
    if (!placed && !pooled)
        return;

    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES], physical = VK_NULL_HANDLE;
    uint32_t count = MAX_PHYSICAL_DEVICES;
    if (hi->base.fn.vkEnumeratePhysicalDevices(hi->base.instance, &count, devices) >= 0) {
        for (uint32_t i = 0; i < count && !physical; i++) {
            char uuids[UUID_TEXT];
            import_uuids(&hi->base, devices[i], uuids);
            if (!strcmp(uuids[0] ? uuids : "-", want->uuids))
                physical = devices[i];
        }
    }
    pthread_mutex_lock(&g_instance_lock);
    bool have = spare_find(hi, &want->device) != nullptr;
    bool room = false;
    for (unsigned i = 0; i < SPARES_MAX; i++)
        room |= !hi->spares[i].shell;
    pthread_mutex_unlock(&g_instance_lock);
    if (have || !room || !physical)
        return;

    MvkConnection *s = calloc(1, sizeof(*s));
    if (!s)
        return;
    if (!MvkQueueSyncInit(s)) {
        free(s);
        return;
    }
    s->library = hi->base.library;
    s->gipa = hi->base.gipa;
    s->instance = hi->base.instance;
    s->fn = hi->base.fn;
    d = (MvkDecoder){want->device.bytes, want->device.bytes, want->device.bytes + want->device.size, 0, s, arena, 0,
                     FILL_ARENA};
    mvk_get_u64(&d);
    mvk_get_u64(&d);
    VkDeviceCreateInfo dinfo;
    mvk_get_VkDeviceCreateInfo(&d, &dinfo);
    uint32_t queues = mvk_get_u32(&d);
    uint64_t began = mime_now_ns();
    r = d.error ? VK_ERROR_INITIALIZATION_FAILED : device_create(s, &d, physical, 0, dinfo, queues, false);
    uint64_t took = (mime_now_ns() - began) / 1000000;
    if (r == VK_SUCCESS && s->queue_count == queues) {
        pthread_mutex_lock(&g_instance_lock);
        for (unsigned i = 0; i < SPARES_MAX && s; i++) {
            if (!hi->spares[i].shell && request_copy(&hi->spares[i].key, &want->device)) {
                hi->spares[i].shell = s;
                hi->spares[i].made = mime_now_ns();
                s = nullptr;
            }
        }
        pthread_mutex_unlock(&g_instance_lock);
    }
    mime_info("vulkan: a device is made ahead, %llu ms, %s", (unsigned long long)took, s ? "not kept" : "kept");
    if (s) {
        if (s->device)
            shell_destroy(s);
        else {
            MvkQueueSyncDestroy(s);
            free(s);
        }
    }
}

/* a process that asks for the same device while it is being made waits for it. */
static void spare_make(const Learned *want, uint8_t *arena)
{
    pthread_mutex_lock(&g_instance_lock);
    g_building = true;
    g_building_key = &want->device;
    pthread_mutex_unlock(&g_instance_lock);
    spare_make_on(want, arena);
    pthread_mutex_lock(&g_instance_lock);
    g_building = false;
    pthread_cond_broadcast(&g_spare_made);
    pthread_mutex_unlock(&g_instance_lock);
}

/* discard spares outside the recent request list. */
static void spare_prune(const Learned *want, unsigned n)
{
    MvkConnection *doomed[SPARES_MAX * SPARES_MAX];
    unsigned count = 0;
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned h = 0; h < SPARES_MAX; h++) {
        for (unsigned i = 0; g_pool[h] && i < SPARES_MAX; i++) {
            Spare *spare = &g_pool[h]->spares[i];
            bool keep = false;
            for (unsigned j = 0; j < n && spare->shell; j++)
                keep |= request_same(&spare->key, &want[j].device);
            if (spare->shell && !keep) {
                doomed[count++] = spare->shell;
                spare->shell = nullptr;
                request_free(&spare->key);
            }
        }
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < count; i++)
        shell_destroy(doomed[i]);
}

/* release idle spares; recreate them when a process makes a matching device. */
static void spare_expire(void)
{
    /* device destruction can stall other connections in the driver. */
    if (guest_recently_active())
        return;

    MvkConnection *doomed[SPARES_MAX * SPARES_MAX];
    unsigned count = 0;
    uint64_t now = mime_now_ns();
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned h = 0; h < SPARES_MAX; h++) {
        for (unsigned i = 0; g_pool[h] && i < SPARES_MAX; i++) {
            Spare *spare = &g_pool[h]->spares[i];
            if (spare->shell && now - spare->made > SPARE_IDLE_NS) {
                doomed[count++] = spare->shell;
                spare->shell = nullptr;
                request_free(&spare->key);
            }
        }
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < count; i++)
        shell_destroy(doomed[i]);
}

/* prepare the first request immediately; wait for quiet guest connections before the others. */
static void spare_fill(bool quiet)
{
    Learned want[SPARES_MAX] = {};
    unsigned n = 0;
    pthread_mutex_lock(&g_learned_lock);
    for (; n < g_learned_count && n < SPARES_MAX; n++) {
        if (!request_copy(&want[n].instance, &g_learned[n].instance) ||
            !request_copy(&want[n].device, &g_learned[n].device))
            break;
        memcpy(want[n].uuids, g_learned[n].uuids, sizeof(want[n].uuids));
    }
    pthread_mutex_unlock(&g_learned_lock);
    uint8_t *arena = malloc(FILL_ARENA);
    if (arena) {
        spare_prune(want, n);
        for (unsigned i = 0; i < n && (quiet || !i); i++)
            spare_make(&want[i], arena);
    }
    free(arena);
    for (unsigned i = 0; i < SPARES_MAX; i++) {
        request_free(&want[i].instance);
        request_free(&want[i].device);
    }
}

/* remember the successful request and schedule a replacement spare if none remains. */
static void device_learn(MvkConnection *c, VkPhysicalDevice physical, const Request *key)
{
    HostInstance *hi = c->host_instance;
    if (!hi || !hi->key.size || !key->size)
        return;
    char uuids[UUID_TEXT];
    import_uuids(c, physical, uuids);
    learned_note(uuids[0] ? uuids : "-", &hi->key, key);
    pthread_mutex_lock(&g_instance_lock);
    bool missing = !spare_find(hi, key);
    pthread_mutex_unlock(&g_instance_lock);
    if (missing)
        maker_request(REFILL_DELAY_NS, true);
}

static void create_device(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkPhysicalDevice physical = (VkPhysicalDevice)mvk_get_handle(d, 1);
    uint64_t id = mvk_get_u64(d);
    const uint8_t *settings = d->p;
    VkDeviceCreateInfo info;
    mvk_get_VkDeviceCreateInfo(d, &info);
    size_t settings_size = (size_t)(d->p - settings);
    uint32_t queues = mvk_get_u32(d);
    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (!d->error && physical && !c->device) {
        Request key = {};
        HostInstance *hi = c->host_instance;
        uint64_t hint = presentation_device_hint(c, d, &info, queues);
        /* The expanded request never reuses a single-queue spare and is not
         * learned or persisted by the spare-device cache. */
        bool allow_spare = !hint && !g_no_spare;
#ifdef __linux__
        /* A prewarmed device was created without the connection's placed-memory probe. */
        if (device_vram_types(c, physical))
            allow_spare = false;
#endif
        bool known = allow_spare && device_request(&key, d, queues);
        uint64_t began = mime_now_ns();
        MvkConnection *spare = known && hi ? spare_take(hi, &key, physical, queues) : nullptr;
        if (spare) {
            device_adopt(c, d, id, spare, queues);
            result = VK_SUCCESS;
        } else {
            result = device_create(c, d, physical, id, info, queues, hint);
        }
        mime_info("vulkan: connection %u has its device after %llu us, %s", c->index,
                  (unsigned long long)((mime_now_ns() - began) / 1000), spare ? "made ahead" : "made now");
        if (result == VK_SUCCESS && known)
            device_learn(c, physical, &key);
        if (result == VK_SUCCESS)
            shader_cache_init(c, settings, settings_size);
        request_free(&key);
    }
    mvk_put_u32(e, (uint32_t)result);
#ifdef __linux__
    if (result == VK_SUCCESS && device_vram_types(c, physical))
        mvk_put_u32(e, c->vram_types);
#endif
    mvk_reply_end(call);
}

/* destroy presenter swapchains before their device and its function pointers become invalid. */
static void destroy_device(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    if (call->in.error || !c->device || lookup(c, id) != (uint64_t)(uintptr_t)c->device)
        return;
    mvk_wsi_close(c);
    stop_watcher(c);
    MvkDeviceGuard idle = MvkDeviceEnter(c);
    c->fn.vkDeviceWaitIdle(c->device);
    MvkDeviceLeave(&idle);
    mvk_d12pipe_close(c);
    mvk_video_close(c);
    if (!destroy_leftovers(c)) {
        publish_device_loss(c);
        return;
    }
    shader_cache_close(c);
    mvk_budget_forget(c->device);
    mime_import_buffer_forget(c->device);
    MvkDeviceGuard destroy = MvkDeviceEnter(c);
    c->fn.vkDestroyDevice(c->device, nullptr);
    if (c->queue_sync) {
        c->queue_sync->fifo_queue = VK_NULL_HANDLE;
        c->queue_sync->present_queue = VK_NULL_HANDLE;
        c->queue_sync->d12_present_queue = VK_NULL_HANDLE;
    }
    MvkDeviceLeave(&destroy);
    bind(c, id, 0);
    c->device = VK_NULL_HANDLE;
    c->physical_device = VK_NULL_HANDLE;
    c->queue_count = 0;
    memset(c->mirrors, 0, sizeof(c->mirrors));
    c->mirror_count = 0;
    c->mirror_hi = 0;
    c->mirrors_pending = false;
    mirror_profile_reset(c, MVK_MIRRORS);
}

/* ------------------------------------------------------------------ memory. */

#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif
#define PREFAULT_MIN (8ull << 20)
#define PREFAULT_THREADS 4
#define PREFAULT_STEP (4ull << 20)

typedef struct Prefault {
    uint8_t *start;
    size_t length;
} Prefault;

/* populate a few MiB per call to avoid blocking guest page faults on the memory map lock. */
static void *prefault_main(void *arg)
{
    const Prefault *p = arg;
    for (size_t at = 0; at < p->length; at += PREFAULT_STEP)
        if (madvise(p->start + at, MIME_MIN((size_t)PREFAULT_STEP, p->length - at), MADV_POPULATE_WRITE) != 0)
            break;
    return nullptr;
}

/*
 * the driver pins imported pages, faulting untouched ones serially: 25 ms for 64 MiB, up to 100 ms in the
 * machine while other guest faults wait. parallel prefaulting takes 5 ms. these pages would be pinned anyway,
 * so it uses no extra memory.
 */
static void prefault(void *host, uint64_t span)
{
    if (span < PREFAULT_MIN)
        return;
    uint64_t share = MIME_ALIGN_UP(span / PREFAULT_THREADS, 2ull << 20);
    Prefault parts[PREFAULT_THREADS];
    pthread_t threads[PREFAULT_THREADS];
    bool started[PREFAULT_THREADS] = {};
    uint32_t count = 0;
    for (uint64_t at = 0; at < span; at += share)
        parts[count++] = (Prefault){(uint8_t *)host + at, (size_t)MIME_MIN(share, span - at)};
    for (uint32_t i = 1; i < count; i++)
        started[i] = pthread_create(&threads[i], nullptr, prefault_main, &parts[i]) == 0;
    prefault_main(&parts[0]);
    for (uint32_t i = 1; i < count; i++) {
        if (started[i])
            pthread_join(threads[i], nullptr);
        else
            prefault_main(&parts[i]);
    }
}

void mvk_prefault(void *host, uint64_t span) { prefault(host, span); }

/* A placed range must never pass through the guest RAM import path. */
static void allocate_memory(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkMemoryAllocateInfo info;
    mvk_get_VkMemoryAllocateInfo(d, &info);
    uint64_t pa = mvk_get_u64(d);
    uint64_t span = mvk_get_u64(d);
    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImportMemoryHostPointerInfoEXT import = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    bool tracking_ready = !d->error && c->device && table_chunk(c, id, true) && reverse_reserve(c, 1);
    if (!d->error && c->device && !tracking_ready)
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (tracking_ready) {
#ifdef __linux__
        if (pa >= MIME_WINDOW_VRAM) {
            if (info.memoryTypeIndex < 32 && (c->vram_types & (1u << info.memoryTypeIndex)) &&
                info.allocationSize && info.allocationSize <= span && span <= MIME_WINDOW_VRAM_SIZE &&
                span == MIME_ALIGN_UP(info.allocationSize, MIME_WINDOW_ALIGN) &&
                pa <= MIME_WINDOW_VRAM + MIME_WINDOW_VRAM_SIZE - span) {
                uint64_t requested = info.allocationSize;
                info.allocationSize = span;
                result = c->fn.vkAllocateMemory(c->device, &info, nullptr, &memory);
                if (result == VK_SUCCESS && !mvk_vram_place(c, pa, requested, memory)) {
                    c->fn.vkFreeMemory(c->device, memory, nullptr);
                    result = VK_ERROR_MEMORY_MAP_FAILED;
                }
            }
        } else
#endif
        if (pa) {
            void *host = mime_vm_phys(c->vm, pa, span);
            if (host && c->host_import && span % c->import_alignment == 0 && span >= info.allocationSize) {
                prefault(host, span);
                import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
                import.pHostPointer = host;
                import.pNext = info.pNext;
                info.pNext = &import;
                info.allocationSize = span;
                result = c->fn.vkAllocateMemory(c->device, &info, nullptr, &memory);
#ifdef __linux__
                if (result == VK_SUCCESS && span >= (256u << 10))
                    mime_kvm_prefault(c->vm, pa, span);
#endif
            }
        } else {
            result = c->fn.vkAllocateMemory(c->device, &info, nullptr, &memory);
        }
        if (result == VK_SUCCESS) {
            bind(c, id, (uint64_t)memory);
            mvk_track(c, (uint64_t)memory, MVK_KIND_VkDeviceMemory);
        }
    }
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

static void reply_result(MvkCall *call, VkResult result);

static void free_memory(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    VkDeviceMemory memory = (VkDeviceMemory)lookup(c, id);
    VkResult result = VK_SUCCESS;
    if (memory && c->device) {
#ifdef __linux__
        if (c->vram_types && !mvk_vram_unplace(c, memory)) {
            publish_device_loss(c);
            result = VK_ERROR_DEVICE_LOST;
        }
#endif
        if (result == VK_SUCCESS) {
            c->fn.vkFreeMemory(c->device, memory, nullptr);
            mvk_forget(c, (uint64_t)memory);
        }
    }
    if (result == VK_SUCCESS)
        bind(c, id, 0);
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

/* ------------------------------------------------------------------ command buffers. */

static void allocate_command_buffers(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandBufferAllocateInfo info;
    mvk_get_VkCommandBufferAllocateInfo(d, &info);
    uint32_t n = info.commandBufferCount;
    uint64_t *ids = mvk_alloc(d, sizeof(uint64_t) * (n ? n : 1));
    for (uint32_t i = 0; i < n && !d->error; i++) {
        ids[i] = mvk_get_u64(d);
        if (!d->error && !table_chunk(c, ids[i], true)) {
            if (call->header.reply != MVK_NO_REPLY)
                reply_result(call, VK_ERROR_OUT_OF_HOST_MEMORY);
            return;
        }
    }
    if (!d->error && (!reverse_reserve(c, n) || !pool_of_reserve(c, n))) {
        if (call->header.reply != MVK_NO_REPLY)
            reply_result(call, VK_ERROR_OUT_OF_HOST_MEMORY);
        return;
    }
    MvkEncoder *e = mvk_reply_begin(call);
    VkCommandBuffer *buffers = mvk_alloc(d, sizeof(VkCommandBuffer) * (n ? n : 1));
    VkResult result = d->error || !c->device ? VK_ERROR_INITIALIZATION_FAILED
                                             : c->fn.vkAllocateCommandBuffers(c->device, &info, buffers);
    if (result == VK_SUCCESS) {
        if (info.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
            c->has_secondary = true;
        for (uint32_t i = 0; i < n; i++) {
            bind(c, ids[i], (uint64_t)(uintptr_t)buffers[i]);
            pool_of_put(c, buffers[i], info.commandPool);
        }
    }
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

static void free_command_buffers(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandPool pool = (VkCommandPool)mvk_get_handle(d, 0);
    uint32_t n = mvk_get_u32(d);
    VkCommandBuffer *buffers = mvk_alloc(d, sizeof(VkCommandBuffer) * (n ? n : 1));
    uint64_t *ids = mvk_alloc(d, sizeof(*ids) * (n ? n : 1));
    for (uint32_t i = 0; i < n && !d->error; i++) {
        ids[i] = mvk_get_u64(d);
        buffers[i] = (VkCommandBuffer)(uintptr_t)lookup(c, ids[i]);
    }
    VkResult result = d->error ? VK_ERROR_INITIALIZATION_FAILED : !c->device ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    if (result == VK_SUCCESS) {
        c->fn.vkFreeCommandBuffers(c->device, pool, n, buffers);
        for (uint32_t i = 0; i < n; i++) {
            pool_of_del(c, buffers[i]);
            bind(c, ids[i], 0);
        }
    }
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

typedef struct MvkStreamState {
    bool in_rendering;
    bool bad_gfx;
    bool bad_comp;
    bool failed;
} MvkStreamState;

static void run_stream_part(MvkCall *outer, VkCommandBuffer buffer, const uint8_t *stream, size_t size,
                            MvkStreamState *st);

static void run_stream(MvkCall *outer, VkCommandBuffer buffer, const uint8_t *stream, size_t size)
{
    MvkStreamState st = {};
    run_stream_part(outer, buffer, stream, size, &st);
}

/*
 * records begin information and command chunks from the guest stream. copy chunks before decoding because the
 * guest may modify them.
 */
/*
 * copy command streams into a recording worker pool with one arena per worker. recordings from the same
 * command pool stay serial as Vulkan requires. submissions, resets, frees and allocations wait for all
 * earlier recordings. small streams, secondary command buffers and streams executing secondary buffers stay
 * on the connection thread.
 */
typedef struct MvkRecord {
    struct MvkRecord *queued; /* worker pool list. */
    struct MvkRecord *next;   /* connection list, newest first. */
    struct MvkRecord *after;  /* wait for the previous recording from this command pool. */
    MvkConnection *conn;
    VkCommandBuffer buffer;
    VkCommandPool pool;
    VkCommandBufferBeginInfo info;
    uint8_t *stream;
    size_t stream_cap;
    size_t size;
    volatile int done;
    VkResult result;
} MvkRecord;

#define RECORD_ASIDE_MIN 4096u
#define RECORD_FREE_MAX 32u
#define RECORD_STREAM_CACHE_MAX (4u << 20)

static pthread_mutex_t g_record_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_record_work = PTHREAD_COND_INITIALIZER;
static MvkRecord *g_record_first, *g_record_last;
static uint32_t g_recorders;
#define RECORDERS_MAX 8
static uint8_t *g_recorder_arenas[RECORDERS_MAX];

static void record_recycle(MvkConnection *c, MvkRecord *r)
{
    if (c->record_free_count < RECORD_FREE_MAX) {
        if (r->stream_cap > RECORD_STREAM_CACHE_MAX) {
            free(r->stream);
            r->stream = nullptr;
            r->stream_cap = 0;
        }
        r->next = c->record_free;
        c->record_free = r;
        c->record_free_count++;
        return;
    }
    free(r->stream);
    free(r);
}

static void record_failed(MvkConnection *c, VkCommandBuffer buffer, VkCommandPool pool, VkResult result)
{
    MvkRecord *r = calloc(1, sizeof(*r));
    if (!r)
        return;
    r->conn = c;
    r->buffer = buffer;
    r->pool = pool;
    r->done = 1;
    r->result = result;
    r->next = c->records;
    c->records = r;
}

static void record_free_pool(MvkConnection *c)
{
    while (c->record_free) {
        MvkRecord *r = c->record_free;
        c->record_free = r->next;
        free(r->stream);
        free(r);
    }
    c->record_free_count = 0;
}

#define ARENA_KEEP_BYTES (1u << 20)

static void trim_arena_tail(uint8_t *arena, size_t used)
{
    if (!arena || used <= ARENA_KEEP_BYTES)
        return;
    uintptr_t start = MIME_ALIGN_UP((uintptr_t)(arena + ARENA_KEEP_BYTES), (uintptr_t)MIME_PAGE_SIZE);
    uintptr_t end = MIME_ALIGN_UP((uintptr_t)(arena + used), (uintptr_t)MIME_PAGE_SIZE);
    if (end > start)
        madvise((void *)start, end - start, MADV_DONTNEED);
}

static VkResult record_stream(MvkConnection *c, VkCommandBuffer buffer, const VkCommandBufferBeginInfo *info,
                              const uint8_t *stream, size_t size, uint8_t *arena, size_t arena_size,
                              size_t *used_out)
{
    MvkCall outer = {.conn = c, .fn = &c->fn};
    outer.header.reply = MVK_NO_REPLY;
    outer.in = (MvkDecoder){nullptr, nullptr, nullptr, 0, c, arena, 0, arena_size};
    VkResult result = c->fn.vkBeginCommandBuffer(buffer, info);
    if (result != VK_SUCCESS)
        return result;
    run_stream(&outer, buffer, stream, size);
    result = c->fn.vkEndCommandBuffer(buffer);
    if (used_out)
        *used_out = outer.in.arena_used;
    return result;
}

static void wait_record(MvkConnection *c, MvkRecord *r)
{
    for (unsigned i = 0; i < 512u; i++) {
        if (__atomic_load_n(&r->done, __ATOMIC_ACQUIRE))
            return;
#if defined(__x86_64__) || defined(__i386__)
        __asm__ volatile("pause");
#elif defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }
    pthread_mutex_lock(&c->record_lock);
    c->record_waiters++;
    while (!__atomic_load_n(&r->done, __ATOMIC_ACQUIRE))
        pthread_cond_wait(&c->record_done, &c->record_lock);
    c->record_waiters--;
    pthread_mutex_unlock(&c->record_lock);
}

static void *recorder_main(void *arg)
{
    uint8_t *arena = arg;
    mime_set_thread_name("mime-vk-record");
    t_recorder = true;
    for (;;) {
        pthread_mutex_lock(&g_record_lock);
        while (!g_record_first)
            pthread_cond_wait(&g_record_work, &g_record_lock);
        MvkRecord *r = g_record_first;
        g_record_first = r->queued;
        if (!g_record_first)
            g_record_last = nullptr;
        pthread_mutex_unlock(&g_record_lock);
        MvkConnection *c = r->conn;
        if (r->after)
            wait_record(c, r->after);
        if (r->after && r->after->result != VK_SUCCESS)
            r->result = r->after->result;
        else if (arena) {
            size_t used = 0;
            r->result = record_stream(c, r->buffer, &r->info, r->stream, r->size, arena, ARENA_SIZE, &used);
            trim_arena_tail(arena, used);
        } else
            r->result = VK_ERROR_OUT_OF_HOST_MEMORY;
        pthread_mutex_lock(&c->record_lock);
        __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
        __atomic_sub_fetch(&c->records_pending, 1, __ATOMIC_RELEASE);
        if (c->record_waiters)
            pthread_cond_broadcast(&c->record_done);
        pthread_mutex_unlock(&c->record_lock);
    }
    return nullptr;
}

static void record_push(MvkRecord *r)
{
    pthread_mutex_lock(&g_record_lock);
    if (!g_recorders) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        uint32_t wanted = cpus > 4 ? (uint32_t)(cpus / 2 < RECORDERS_MAX ? cpus / 2 : RECORDERS_MAX) : 2;
        for (uint32_t i = 0; i < wanted; i++) {
            g_recorder_arenas[i] = malloc(ARENA_SIZE);
            if (!g_recorder_arenas[i])
                break;
            pthread_t thread;
            if (pthread_create(&thread, nullptr, recorder_main, g_recorder_arenas[i])) {
                free(g_recorder_arenas[i]);
                g_recorder_arenas[i] = nullptr;
                continue;
            }
            pthread_detach(thread);
            g_recorders++;
        }
    }
    if (!g_recorders) {
        pthread_mutex_unlock(&g_record_lock);
        uint8_t *arena = malloc(ARENA_SIZE);
        size_t used = 0;
        if (r->after)
            wait_record(r->conn, r->after);
        if (r->after && r->after->result != VK_SUCCESS)
            r->result = r->after->result;
        else
            r->result = arena ? record_stream(r->conn, r->buffer, &r->info, r->stream, r->size, arena, ARENA_SIZE,
                                              &used)
                              : VK_ERROR_OUT_OF_HOST_MEMORY;
        free(arena);
        pthread_mutex_lock(&r->conn->record_lock);
        __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
        __atomic_sub_fetch(&r->conn->records_pending, 1, __ATOMIC_RELEASE);
        if (r->conn->record_waiters)
            pthread_cond_broadcast(&r->conn->record_done);
        pthread_mutex_unlock(&r->conn->record_lock);
        return;
    }
    r->queued = nullptr;
    if (g_record_last)
        g_record_last->queued = r;
    else
        g_record_first = r;
    g_record_last = r;
    pthread_cond_signal(&g_record_work);
    pthread_mutex_unlock(&g_record_lock);
}

/* waits for and releases all queued recordings. */
static void drain_records(MvkConnection *c)
{
    if (!c->records)
        return;
    if (__atomic_load_n(&c->records_pending, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&c->record_lock);
        c->record_waiters++;
        while (__atomic_load_n(&c->records_pending, __ATOMIC_ACQUIRE))
            pthread_cond_wait(&c->record_done, &c->record_lock);
        c->record_waiters--;
        pthread_mutex_unlock(&c->record_lock);
    }
    while (c->records) {
        MvkRecord *r = c->records;
        c->records = r->next;
        record_recycle(c, r);
    }
}

static bool records_waited_for(MvkCall *call, uint32_t op)
{
    MvkConnection *c = call->conn;
    switch (op) {
    case MVK_OP_RESET_COMMAND_BUFFER: {
        MvkDecoder peek = call->in;
        VkCommandBuffer buf = (VkCommandBuffer)(uintptr_t)mvk_get_handle(&peek, 1);
        VkCommandPool pool = buf ? pool_of(c, buf) : VK_NULL_HANDLE;
        if (!pool)
            return true;
        for (MvkRecord *r = c->records; r; r = r->next)
            if (r->pool == pool)
                return true;
        return false;
    }
    case MVK_OP_RESET_COMMAND_POOL: {
        MvkDecoder peek = call->in;
        VkCommandPool pool = (VkCommandPool)mvk_get_handle(&peek, 0);
        if (!pool)
            return true;
        for (MvkRecord *r = c->records; r; r = r->next)
            if (r->pool == pool)
                return true;
        return false;
    }
    case MVK_OP_ALLOCATE_COMMAND_BUFFERS:
    case MVK_OP_FREE_COMMAND_BUFFERS:
    case MVK_OP_DESTROY_COMMAND_POOL:
    case MVK_OP_DESTROY_DEVICE:
    case MVK_OP_FREE_MEMORY:
    case MVK_OP_DESTROY_DESCRIPTOR_POOL:
    case MVK_OP_RESET_DESCRIPTOR_POOL:
    case MVK_OP_FREE_DESCRIPTOR_SETS:
    case MVK_OP_DESTROY_EVENT:
    case MVK_OP_vkTrimCommandPool:
    case MVK_OP_vkDestroyPipeline:
    case MVK_OP_vkDestroyPipelineLayout:
    case MVK_OP_vkDestroyBuffer:
    case MVK_OP_vkDestroyImage:
    case MVK_OP_vkDestroyImageView:
    case MVK_OP_vkDestroyBufferView:
    case MVK_OP_vkDestroySampler:
    case MVK_OP_vkDestroyDescriptorSetLayout:
    case MVK_OP_vkDestroyQueryPool:
    case MVK_OP_vkDestroyFramebuffer:
    case MVK_OP_vkDestroyRenderPass:
    case MVK_OP_vkDestroyShaderEXT:
    case MVK_OP_vkDestroyAccelerationStructureKHR:
    case MVK_OP_vkDestroyIndirectCommandsLayoutEXT:
        return true;
    default:
        return false;
    }
}

/* detects secondary command buffer execution, which requires prior recording. */
static bool executes_others(const uint8_t *stream, size_t size)
{
    for (size_t at = 0; at + sizeof(MvkStreamCommand) <= size;) {
        MvkStreamCommand h;
        memcpy(&h, stream + at, sizeof(h));
        if (h.size < sizeof(h) || (h.size & 7) || h.size > size - at)
            return false;
        if (h.op == MVK_OP_vkCmdExecuteCommands)
            return true;
        at += h.size;
    }
    return false;
}

static void record(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandBuffer buffer = (VkCommandBuffer)(uintptr_t)mvk_get_handle(d, 1);
    VkCommandBufferBeginInfo info;
    mvk_get_VkCommandBufferBeginInfo(d, &info);
    uint64_t pa = mvk_get_u64(d);
    uint64_t raw_total = mvk_get_u64(d);
    bool parallel_hint = (raw_total & MVK_RECORD_PARALLEL_BIT) != 0;
    uint64_t total = raw_total & ~MVK_RECORD_PARALLEL_BIT;
    if (d->error || !buffer || !c->device || total > (1ull << 31))
        return;
    if (c->records && !__atomic_load_n(&c->records_pending, __ATOMIC_ACQUIRE))
        drain_records(c);
    VkCommandPool pool = pool_of(c, buffer);
    bool want_aside = pool && total >= RECORD_ASIDE_MIN && !info.pInheritanceInfo && !call->submit_follows &&
                      (parallel_hint || call->record_follows);
    if (!want_aside && (!total || pa)) {
        const uint8_t *ptrs[256];
        size_t lens[256];
        uint32_t nchunks = 0;
        bool direct_ok = true;
        uint64_t cpa = pa;
        size_t rem = (size_t)total;
        while (cpa && rem) {
            if (nchunks >= 256u) {
                direct_ok = false;
                break;
            }
            MvkStreamChunk *chunk = mime_vm_phys(c->vm, cpa, MVK_STREAM_CHUNK);
            if (!chunk)
                break;
            MvkStreamChunk head = *chunk;
            if (head.pad & MVK_CHUNK_SPANNED) {
                direct_ok = false;
                break;
            }
            size_t n = MIME_MIN((size_t)head.used, (size_t)MVK_STREAM_CHUNK - sizeof(head));
            n = MIME_MIN(n, rem);
            ptrs[nchunks] = (const uint8_t *)(chunk + 1);
            lens[nchunks] = n;
            nchunks++;
            rem -= n;
            cpa = head.next_pa;
        }
        if (direct_ok) {
            MvkRecord *last = nullptr;
            for (MvkRecord *r = c->records; r && !last; r = r->next)
                if (r->pool == pool)
                    last = r;
            bool has_exec = false;
            if (c->has_secondary && c->records) {
                for (uint32_t i = 0; i < nchunks && !has_exec; i++)
                    if (lens[i] && executes_others(ptrs[i], lens[i]))
                        has_exec = true;
            }
            if (last)
                wait_record(c, last);
            if (has_exec)
                drain_records(c);
            MvkCall outer = {.conn = c, .fn = &c->fn};
            outer.header.reply = MVK_NO_REPLY;
            outer.in = (MvkDecoder){nullptr, nullptr, nullptr, 0, c, d->arena + d->arena_used, 0,
                                    d->arena_size - d->arena_used};
            MvkStreamState st = {};
            VkResult begin = c->fn.vkBeginCommandBuffer(buffer, &info);
            if (begin != VK_SUCCESS) {
                mvk_check(call, begin, "vkBeginCommandBuffer");
                record_failed(c, buffer, pool, begin);
                return;
            }
            for (uint32_t i = 0; i < nchunks && !st.failed; i++)
                if (lens[i])
                    run_stream_part(&outer, buffer, ptrs[i], lens[i], &st);
            VkResult result = c->fn.vkEndCommandBuffer(buffer);
            if (result != VK_SUCCESS) {
                mvk_check(call, result, "vkEndCommandBuffer");
                record_failed(c, buffer, pool, result);
            }
            return;
        }
    }
    MvkRecord *rec = nullptr;
    uint8_t *stream = nullptr;
    size_t need = total ? total : 1;
    if (want_aside) {
        if (c->record_free) {
            rec = c->record_free;
            c->record_free = rec->next;
            c->record_free_count--;
        } else {
            rec = calloc(1, sizeof(*rec));
        }
        if (rec) {
            if (rec->stream_cap < need) {
                size_t cap = need < 65536u ? 65536u : need;
                uint8_t *p = realloc(rec->stream, cap);
                if (p) {
                    rec->stream = p;
                    rec->stream_cap = cap;
                } else {
                    record_recycle(c, rec);
                    rec = nullptr;
                }
            }
            if (rec)
                stream = rec->stream;
        }
    }
    if (!stream) {
        want_aside = false;
        if (need > c->record_scratch_cap) {
            size_t cap = need < 65536u ? 65536u : need;
            uint8_t *p = realloc(c->record_scratch, cap);
            if (!p)
                return;
            c->record_scratch = p;
            c->record_scratch_cap = cap;
        }
        stream = c->record_scratch;
    }
    size_t at = 0;
    for (int chunks = 0; pa && at < total && chunks < 1 << 20; chunks++) {
        MvkStreamChunk *chunk = mime_vm_phys(c->vm, pa, MVK_STREAM_CHUNK);
        if (!chunk)
            break;
        MvkStreamChunk head = *chunk;
        size_t n = MIME_MIN((size_t)head.used, (size_t)MVK_STREAM_CHUNK - sizeof(head));
        n = MIME_MIN(n, (size_t)(total - at));
        memcpy(stream + at, chunk + 1, n);
        at += n;
        pa = head.next_pa;
    }
    MvkRecord *last = nullptr;
    for (MvkRecord *r = c->records; r && !last; r = r->next)
        if (r->pool == pool)
            last = r;
    bool has_exec = (c->has_secondary && (c->records || want_aside)) ? executes_others(stream, at) : false;
    bool aside = want_aside && rec && at >= RECORD_ASIDE_MIN && !has_exec;
    if (!aside) {
        if (last)
            wait_record(c, last);
        if (has_exec)
            drain_records(c);
        size_t used = 0;
        VkResult result = record_stream(c, buffer, &info, stream, at, d->arena + d->arena_used,
                                        d->arena_size - d->arena_used, &used);
        if (result != VK_SUCCESS) {
            mvk_check(call, result, result == VK_ERROR_OUT_OF_HOST_MEMORY ? "vkBeginCommandBuffer" : "vkEndCommandBuffer");
            if (rec)
                record_recycle(c, rec);
            record_failed(c, buffer, pool, result);
            return;
        }
        d->arena_used += used;
        if (rec)
            record_recycle(c, rec);
        return;
    }
    rec->queued = nullptr;
    rec->after = last;
    rec->conn = c;
    rec->buffer = buffer;
    rec->pool = pool;
    rec->info = info;
    rec->info.pNext = nullptr;
    rec->size = at;
    rec->done = 0;
    rec->result = VK_SUCCESS;
    rec->next = c->records;
    c->records = rec;
    pthread_mutex_lock(&c->record_lock);
    __atomic_add_fetch(&c->records_pending, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&c->record_lock);
    record_push(rec);
}

static void reset_command_buffer(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkCommandBuffer buffer = (VkCommandBuffer)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t flags = mvk_get_u32(d);
    VkResult result = d->error ? VK_ERROR_INITIALIZATION_FAILED
                     : buffer ? call->fn->vkResetCommandBuffer(buffer, flags) : VK_ERROR_DEVICE_LOST;
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void reset_command_pool(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkCommandPool pool = (VkCommandPool)mvk_get_handle(d, 0);
    uint32_t flags = mvk_get_u32(d);
    VkResult result = d->error ? VK_ERROR_INITIALIZATION_FAILED
                     : call->conn->device ? call->fn->vkResetCommandPool(call->conn->device, pool, flags)
                                          : VK_ERROR_DEVICE_LOST;
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void destroy_command_pool(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkCommandPool pool = (VkCommandPool)lookup(call->conn, id);
    VkResult result = call->conn->device && pool ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
    if (result == VK_SUCCESS) {
        pool_of_del_pool(call->conn, pool);
        call->fn->vkDestroyCommandPool(call->conn->device, pool, nullptr);
        mvk_forget(call->conn, (uint64_t)pool);
    }
    if (result == VK_SUCCESS)
        bind(call->conn, id, 0);
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

/* ------------------------------------------------------------------ queues and synchronization. */

static void notify_semaphore_events(MvkConnection *c)
{
    __atomic_add_fetch(&c->header->events, 1, __ATOMIC_RELEASE);
    mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
}

static uint64_t mirror_publish(MvkConnection *c, uint32_t slot, uint64_t value, bool *wake)
{
    uint64_t cur = __atomic_load_n(&c->header->mirror[slot], __ATOMIC_RELAXED);
    while (value > cur) {
        /* Order the publication before consuming the guest's wake request. */
        if (__atomic_compare_exchange_n(&c->header->mirror[slot], &cur, value, true,
                                        __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            uint64_t published_ns = c->profile ? mime_now_ns() : 0;
            volatile uint64_t *word = &c->header->mirror_wake[slot / 64];
            uint64_t bit = UINT64_C(1) << (slot % 64);
            if ((__atomic_load_n(word, __ATOMIC_SEQ_CST) & bit) && (__atomic_fetch_and(word, ~bit, __ATOMIC_SEQ_CST) & bit))
                *wake = true;
            return published_ns;
        }
    }
    return 0;
}

static void note_mirror_signal(MvkConnection *c, VkSemaphore sem, uint64_t value,
                                uint64_t serial, uint64_t submitted_ns)
{
    if (!c->mirror_count || !sem || !value)
        return;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        if (c->mirrors[i].semaphore == sem) {
            if (value > c->mirrors[i].target) {
                c->mirrors[i].target = value;
                c->mirrors_pending = true;
                mirror_profile_note(c, i, sem, value, serial, submitted_ns);
            }
            return;
        }
    }
}

static void note_timeline_signals(MvkConnection *c, const void *pnext, uint32_t count, const VkSemaphore *semaphores,
                                  uint64_t serial, uint64_t at_ns)
{
    if (!c->mirror_count || !count || !semaphores)
        return;
    const VkTimelineSemaphoreSubmitInfo *ts = nullptr;
    for (const VkBaseInStructure *p = pnext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
            ts = (const VkTimelineSemaphoreSubmitInfo *)p;
            break;
        }
    if (!ts || !ts->signalSemaphoreValueCount || !ts->pSignalSemaphoreValues)
        return;
    uint32_t n = MIME_MIN(count, ts->signalSemaphoreValueCount);
    for (uint32_t i = 0; i < n; i++)
        note_mirror_signal(c, semaphores[i], ts->pSignalSemaphoreValues[i], serial, at_ns);
}

static void forget_mirror(MvkConnection *c, VkSemaphore sem)
{
    if (!c->mirror_count || !sem)
        return;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        if (c->mirrors[i].semaphore == sem) {
            mirror_profile_reset(c, i);
            c->mirrors[i].semaphore = VK_NULL_HANDLE;
            c->mirrors[i].target = 0;
            c->mirrors[i].lazy = false;
            c->mirror_count--;
            while (c->mirror_hi && !c->mirrors[c->mirror_hi - 1].semaphore)
                c->mirror_hi--;
            return;
        }
    }
}

static void queue_submit(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t count = mvk_get_u32(d);
    VkSubmitInfo *submits = mvk_alloc(d, sizeof(VkSubmitInfo) * (count ? count : 1));
    for (uint32_t i = 0; i < count; i++)
        mvk_get_VkSubmitInfo(d, &submits[i]);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    VkResult result = VK_ERROR_DEVICE_LOST;
    if (!d->error && queue) {
        MvkConnection *c = call->conn;
        result = VK_SUCCESS;
        /* wait only for background recordings of command buffers actually referenced in this submission. */
        if (c->records) {
            for (uint32_t i = 0; i < count; i++) {
                for (uint32_t j = 0; j < submits[i].commandBufferCount; j++) {
                    VkCommandBuffer cb = submits[i].pCommandBuffers[j];
                    for (MvkRecord *r = c->records; r; r = r->next) {
                        if (r->buffer == cb) {
                            if (!__atomic_load_n(&r->done, __ATOMIC_ACQUIRE))
                                wait_record(c, r);
                            if (r->result != VK_SUCCESS)
                                result = r->result;
                            break;
                        }
                    }
                }
            }
            if (!__atomic_load_n(&c->records_pending, __ATOMIC_ACQUIRE))
                drain_records(c);
        }
        uint64_t lock_begin = call->conn->profile ? mime_now_ns() : 0;
        uint64_t driver_begin = lock_begin, driver_end = lock_begin;
        if (result == VK_SUCCESS) {
            MvkQueueGuard guard = MvkQueueEnter(call->conn, queue);
            driver_begin = call->conn->profile ? mime_now_ns() : 0;
            result = call->fn->vkQueueSubmit(queue, count, submits, fence);
            driver_end = call->conn->profile ? mime_now_ns() : 0;
            MvkQueueLeave(&guard);
        }
        MhpAdd(call->conn->profile, "queue_submit_lock", driver_begin - lock_begin);
        MhpAdd(call->conn->profile, "queue_submit_driver", driver_end - driver_begin);
        MhpCount(call->conn->profile, "queue_submit_batches", count);
        if (call->conn->profile && call->conn->queue_count) {
            VkQueue zero = call->conn->queues[0].queue;
            unsigned bucket = MvkQueueLockIndex(queue), zero_bucket = MvkQueueLockIndex(zero);
            MhpCount(call->conn->profile, "queue_submit_same_queue0", queue == zero);
            MhpCount(call->conn->profile, "queue_submit_queue0_hash_collision", queue != zero && bucket == zero_bucket);
            if (!(call->header.serial % 64))
                MhpTrace(call->conn->profile, "queue_submit_actual_queue", call->header.serial,
                         (uint64_t)(uintptr_t)queue, bucket, driver_end, driver_end - driver_begin, zero_bucket);
        }
        if (result != VK_SUCCESS)
            MhpCount(call->conn->profile, "queue_submit_errors", 1);
        mvk_check(call, result, "vkQueueSubmit");
        if (result == VK_SUCCESS && call->conn->mirror_count) {
            for (uint32_t i = 0; i < count; i++) {
                for (const VkBaseInStructure *p = submits[i].pNext; p; p = p->pNext) {
                    if (p->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
                        const VkTimelineSemaphoreSubmitInfo *t = (const VkTimelineSemaphoreSubmitInfo *)p;
                        uint32_t n = MIME_MIN(submits[i].signalSemaphoreCount, t->signalSemaphoreValueCount);
                        for (uint32_t k = 0; k < n; k++)
                            note_mirror_signal(call->conn, submits[i].pSignalSemaphores[k],
                                               t->pSignalSemaphoreValues[k], call->header.serial, driver_end);
                    }
                }
            }
        }
    }
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}


void mvk_d12_submit_failed(MvkConnection *c, uint32_t slot, VkResult result)
{
    /* The ring and presentation threads can both report failures. Preserve
     * the first failure and wake the guest after publishing it. */
    int32_t expected = VK_SUCCESS;
    if (!__atomic_compare_exchange_n(&c->header->d12_submit_status[slot], &expected, result, false,
                                     __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return;
    __atomic_add_fetch(&c->header->events, 1, __ATOMIC_RELEASE);
    mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
}

static void queue_submit2(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint32_t slot = MVK_D12_NO_SLOT;
    if (call->header.op == MVK_OP_D12_SUBMIT2) {
        slot = mvk_get_u32(d);
        VkResult failed = slot < MVK_D12_SUBMIT_SLOTS && !d->error
            ? __atomic_load_n(&c->header->d12_submit_status[slot], __ATOMIC_ACQUIRE) : VK_ERROR_DEVICE_LOST;
        if (failed != VK_SUCCESS) {
            if (call->header.reply != MVK_NO_REPLY)
                reply_result(call, failed);
            return;
        }
    }
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t count = mvk_get_u32(d);
    VkSubmitInfo2 *submits = nullptr;
    if (!d->error && count <= (size_t)(d->end - d->p) / sizeof(uint32_t))
        submits = mvk_alloc(d, sizeof(*submits) * (count ? count : 1));
    if (!submits)
        d->error = 1;
    for (uint32_t i = 0; !d->error && i < count; i++)
        mvk_get_VkSubmitInfo2(d, &submits[i]);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    VkResult result = VK_ERROR_DEVICE_LOST;
    if (!d->error && queue && call->fn->vkQueueSubmit2) {
        result = VK_SUCCESS;
        /* wait only for background recordings of command buffers actually referenced in this submission. */
        if (c->records) {
            for (uint32_t i = 0; i < count; i++) {
                for (uint32_t j = 0; j < submits[i].commandBufferInfoCount; j++) {
                    VkCommandBuffer cb = submits[i].pCommandBufferInfos[j].commandBuffer;
                    for (MvkRecord *r = c->records; r; r = r->next) {
                        if (r->buffer == cb) {
                            if (!__atomic_load_n(&r->done, __ATOMIC_ACQUIRE))
                                wait_record(c, r);
                            if (r->result != VK_SUCCESS)
                                result = r->result;
                            break;
                        }
                    }
                }
            }
            if (!__atomic_load_n(&c->records_pending, __ATOMIC_ACQUIRE))
                drain_records(c);
        }
        uint64_t lock_begin = call->conn->profile ? mime_now_ns() : 0;
        uint64_t driver_begin = lock_begin, driver_end = lock_begin;
        if (result == VK_SUCCESS) {
            MvkQueueGuard guard = MvkQueueEnter(call->conn, queue);
            driver_begin = call->conn->profile ? mime_now_ns() : 0;
            result = call->fn->vkQueueSubmit2(queue, count, submits, fence);
            driver_end = call->conn->profile ? mime_now_ns() : 0;
            MvkQueueLeave(&guard);
        }
        MhpAdd(call->conn->profile, "queue_submit2_lock", driver_begin - lock_begin);
        MhpAdd(call->conn->profile, "queue_submit2_driver", driver_end - driver_begin);
        MhpCount(call->conn->profile, "queue_submit2_batches", count);
        if (call->conn->profile && call->conn->queue_count) {
            VkQueue zero = call->conn->queues[0].queue;
            unsigned bucket = MvkQueueLockIndex(queue), zero_bucket = MvkQueueLockIndex(zero);
            MhpCount(call->conn->profile, "queue_submit2_same_queue0", queue == zero);
            MhpCount(call->conn->profile, "queue_submit2_queue0_hash_collision", queue != zero && bucket == zero_bucket);
            if (!(call->header.serial % 64))
                MhpTrace(call->conn->profile, "queue_submit2_actual_queue", call->header.serial,
                         (uint64_t)(uintptr_t)queue, bucket, driver_end, driver_end - driver_begin, zero_bucket);
        }
        if (result != VK_SUCCESS)
            MhpCount(call->conn->profile, "queue_submit2_errors", 1);
        mvk_check(call, result, "vkQueueSubmit2");
        if (result == VK_SUCCESS && call->conn->mirror_count) {
            for (uint32_t i = 0; i < count; i++)
                for (uint32_t k = 0; k < submits[i].signalSemaphoreInfoCount; k++) {
                    note_mirror_signal(call->conn, submits[i].pSignalSemaphoreInfos[k].semaphore,
                                       submits[i].pSignalSemaphoreInfos[k].value, call->header.serial, driver_end);
                }
        }
    }
    if (slot != MVK_D12_NO_SLOT && result != VK_SUCCESS)
        mvk_d12_submit_failed(c, slot, result);
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void d12_present(MvkCall *call)
{
    uint32_t slot = mvk_get_u32(&call->in);
    /* A rejected copy will never signal the binary semaphore this present
     * would put in a native queue wait. */
    if (slot < MVK_D12_SUBMIT_SLOTS && !call->in.error &&
        __atomic_load_n(&call->conn->header->d12_submit_status[slot], __ATOMIC_ACQUIRE) == VK_SUCCESS)
        mvk_wsi_present(call, slot);
}

static void reply_result(MvkCall *call, VkResult result)
{
    if (result == VK_ERROR_DEVICE_LOST)
        publish_device_loss(call->conn);
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

static void queue_bind_sparse(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t count = mvk_get_u32(d);
    VkBindSparseInfo *infos = nullptr;
    if (!d->error && count <= (size_t)(d->end - d->p) / sizeof(uint32_t))
        infos = mvk_alloc(d, sizeof(*infos) * (count ? count : 1));
    for (uint32_t i = 0; infos && !d->error && i < count; i++)
        mvk_get_VkBindSparseInfo(d, &infos[i]);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    VkResult result = VK_ERROR_DEVICE_LOST;
    if (!d->error && infos && queue && call->fn->vkQueueBindSparse) {
        uint64_t at_ns = call->conn->profile ? mime_now_ns() : 0;
        MvkQueueGuard guard = MvkQueueEnter(call->conn, queue);
        result = call->fn->vkQueueBindSparse(queue, count, infos, fence);
        MvkQueueLeave(&guard);
        if (result == VK_SUCCESS && call->conn->mirror_count) {
            for (uint32_t i = 0; i < count; i++)
                note_timeline_signals(call->conn, infos[i].pNext, infos[i].signalSemaphoreCount,
                                      infos[i].pSignalSemaphores, call->header.serial, at_ns);
        }
        mvk_check(call, result, "vkQueueBindSparse");
    }
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

/* idle waits take the presents sent before them in too. */
static void queue_wait_idle(MvkCall *call)
{
    MvkConnection *c = call->conn;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(&call->in, 1);
    mvk_wsi_drain(c);
    MvkQueueGuard guard = MvkQueueEnter(c, queue);
    VkResult result = queue ? call->fn->vkQueueWaitIdle(queue) : VK_ERROR_DEVICE_LOST;
    MvkQueueLeave(&guard);
    VkQueue fifo = MvkFifoQueue(c);
    if (result == VK_SUCCESS && fifo && c->queue_count == 1 && queue == c->queues[0].queue) {
        /* The guest's queue wait used to include native present submissions. */
        guard = MvkQueueEnter(c, fifo);
        result = call->fn->vkQueueWaitIdle(fifo);
        MvkQueueLeave(&guard);
    }
    reply_result(call, result);
}

static void device_wait_idle(MvkCall *call)
{
    MvkConnection *c = call->conn;
    mvk_wsi_drain(c);
    MvkDeviceGuard guard = MvkDeviceEnter(c);
    VkResult result = c->device ? call->fn->vkDeviceWaitIdle(c->device) : VK_ERROR_DEVICE_LOST;
    MvkDeviceLeave(&guard);
    reply_result(call, result);
}

static void create_object(MvkCall *call, int op)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    uint64_t handle = 0;
    if (d->error || !table_chunk(c, id, true) || !reverse_reserve(c, 1)) {
        result = d->error ? VK_ERROR_INITIALIZATION_FAILED : VK_ERROR_OUT_OF_HOST_MEMORY;
    } else if (op == MVK_OP_CREATE_FENCE) {
        VkFenceCreateInfo info;
        mvk_get_VkFenceCreateInfo(d, &info);
        if (!d->error && c->device)
            result = c->fn.vkCreateFence(c->device, &info, nullptr, (VkFence *)&handle);
    } else if (op == MVK_OP_CREATE_SEMAPHORE) {
        VkSemaphoreCreateInfo info;
        mvk_get_VkSemaphoreCreateInfo(d, &info);
        if (!d->error && c->device)
            result = c->fn.vkCreateSemaphore(c->device, &info, nullptr, (VkSemaphore *)&handle);
    } else if (op == MVK_OP_CREATE_EVENT) {
        VkEventCreateInfo info;
        mvk_get_VkEventCreateInfo(d, &info);
        if (!d->error && c->device)
            result = c->fn.vkCreateEvent(c->device, &info, nullptr, (VkEvent *)&handle);
    } else if (op == MVK_OP_CREATE_DESCRIPTOR_POOL) {
        VkDescriptorPoolCreateInfo info;
        mvk_get_VkDescriptorPoolCreateInfo(d, &info);
        if (!d->error && c->device) {
            /* Guest pool reset and teardown explicitly release tracked sets. */
            info.flags |= VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
            result = c->fn.vkCreateDescriptorPool(c->device, &info, nullptr, (VkDescriptorPool *)&handle);
        }
    }
    if (result == VK_SUCCESS) {
        bind(c, id, handle);
        mvk_track(c, handle, op == MVK_OP_CREATE_FENCE       ? MVK_KIND_VkFence
                             : op == MVK_OP_CREATE_SEMAPHORE ? MVK_KIND_VkSemaphore
                             : op == MVK_OP_CREATE_EVENT     ? MVK_KIND_VkEvent
                                                             : MVK_KIND_VkDescriptorPool);
    }
    mvk_check(call, result, "creating a synchronization object");
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void destroy_object(MvkCall *call, int op)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    uint64_t handle = lookup(c, id);
    VkResult result = handle && c->device ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
    if (handle && c->device) {
        if (op == MVK_OP_DESTROY_FENCE)
            c->fn.vkDestroyFence(c->device, (VkFence)handle, nullptr);
        else if (op == MVK_OP_DESTROY_SEMAPHORE) {
            forget_mirror(c, (VkSemaphore)handle);
            mvk_unwatch(c, (VkSemaphore)handle);
            c->fn.vkDestroySemaphore(c->device, (VkSemaphore)handle, nullptr);
        }
        else if (op == MVK_OP_DESTROY_EVENT)
            c->fn.vkDestroyEvent(c->device, (VkEvent)handle, nullptr);
        else if (op == MVK_OP_DESTROY_DESCRIPTOR_POOL)
            c->fn.vkDestroyDescriptorPool(c->device, (VkDescriptorPool)handle, nullptr);
        mvk_forget(c, handle);
    }
    if (result == VK_SUCCESS)
        bind(c, id, 0);
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void wait_fences(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    uint32_t n = mvk_get_u32(d);
    VkFence *fences = mvk_alloc(d, sizeof(VkFence) * (n ? n : 1));
    for (uint32_t i = 0; i < n; i++)
        fences[i] = (VkFence)mvk_get_handle(d, 0);
    uint32_t all = mvk_get_u32(d);
    uint64_t timeout = mvk_get_u64(d);
    reply_result(call, d->error || !call->conn->device
                           ? VK_ERROR_DEVICE_LOST
                           : call->fn->vkWaitForFences(call->conn->device, n, fences, all, timeout));
}

static void fence_status(MvkCall *call)
{
    VkFence fence = (VkFence)mvk_get_handle(&call->in, 0);
    reply_result(call, call->conn->device ? call->fn->vkGetFenceStatus(call->conn->device, fence) : VK_ERROR_DEVICE_LOST);
}

static void reset_fences(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    uint32_t n = mvk_get_u32(d);
    VkFence *fences = mvk_alloc(d, sizeof(VkFence) * (n ? n : 1));
    for (uint32_t i = 0; i < n && !d->error; i++)
        fences[i] = (VkFence)mvk_get_handle(d, 0);
    VkResult result = d->error ? VK_ERROR_INITIALIZATION_FAILED
                      : !call->conn->device ? VK_ERROR_DEVICE_LOST
                                            : call->fn->vkResetFences(call->conn->device, n, fences);
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void wait_semaphores(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkSemaphoreWaitInfo info;
    mvk_get_VkSemaphoreWaitInfo(d, &info);
    uint64_t timeout = mvk_get_u64(d);
    VkResult r = d->error || !call->conn->device ? VK_ERROR_DEVICE_LOST
                                                 : call->fn->vkWaitSemaphores(call->conn->device, &info, timeout);
    reply_result(call, r);
}

static void semaphore_value(MvkCall *call)
{
    VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(&call->in, 0);
    uint64_t value = 0;
    VkResult result = call->conn->device ? call->fn->vkGetSemaphoreCounterValue(call->conn->device, semaphore, &value)
                                         : VK_ERROR_DEVICE_LOST;
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_u32(e, (uint32_t)result);
    mvk_put_u64(e, value);
    mvk_reply_end(call);
}

/* descriptor bytes pointed to by the guest union. */
static void get_descriptor(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkDescriptorGetInfoEXT info = {VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT};
    info.type = (VkDescriptorType)mvk_get_u32(d);
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorImageInfo image = {};
    VkDescriptorAddressInfoEXT address = {VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT};
    if (info.type == VK_DESCRIPTOR_TYPE_SAMPLER) {
        sampler = (VkSampler)mvk_get_handle(d, 0);
        info.data.pSampler = &sampler;
    } else if (info.type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR ||
               info.type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_NV) {
        info.data.accelerationStructure = mvk_get_u64(d);
    } else if (info.type <= VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT && mvk_get_u32(d)) {
        switch (info.type) {
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
            image.sampler = (VkSampler)mvk_get_handle(d, 0);
            image.imageView = (VkImageView)mvk_get_handle(d, 0);
            image.imageLayout = (VkImageLayout)mvk_get_u32(d);
            info.data.pSampledImage = &image;
            break;
        default:
            address.address = mvk_get_u64(d);
            address.range = mvk_get_u64(d);
            address.format = (VkFormat)mvk_get_u32(d);
            info.data.pUniformBuffer = &address;
            break;
        }
    }
    uint64_t size = mvk_get_u64(d);
    uint8_t bytes[256] = {};
    if (size > sizeof(bytes))
        size = sizeof(bytes);
    if (!d->error && call->conn->device && call->fn->vkGetDescriptorEXT)
        call->fn->vkGetDescriptorEXT(call->conn->device, &info, (size_t)size, bytes);
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_bytes(e, bytes, (size_t)size);
    mvk_reply_end(call);
}

#define MVK_DESCRIPTOR_BYTES 256u

static void write_descriptors(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    uint64_t pa = mvk_get_u64(d);
    bool sampler = mvk_get_u32(d) != 0;
    uint32_t n = mvk_get_u32(d);
    if (n > MVK_DESCRIPTOR_BATCH || (pa && !n)) {
        mvk_malformed(call, "descriptor writes");
        return;
    }
    VkSamplerCreateInfo *samplers = mvk_alloc(d, (size_t)n * sizeof(*samplers));
    VkResourceDescriptorInfoEXT *resources = mvk_alloc(d, (size_t)n * sizeof(*resources));
    VkHostAddressRangeEXT *out = mvk_alloc(d, (size_t)n * sizeof(*out));
    uint8_t *bytes = mvk_alloc(d, (size_t)n * MVK_DESCRIPTOR_BYTES);
    for (uint32_t i = 0; i < n && !d->error; i++) {
        uint64_t size = mvk_get_u64(d);
        if (size > MVK_DESCRIPTOR_BYTES || (pa && !size)) {
            d->error = 1;
            break;
        }
        out[i] = (VkHostAddressRangeEXT){bytes + (size_t)i * MVK_DESCRIPTOR_BYTES, (size_t)size};
        if (sampler)
            mvk_get_VkSamplerCreateInfo(d, &samplers[i]);
        else
            mvk_get_VkResourceDescriptorInfoEXT(d, &resources[i]);
    }
    VkResult result = VK_ERROR_FEATURE_NOT_PRESENT;
    if (!d->error && call->conn->device) {
        if (sampler && call->fn->vkWriteSamplerDescriptorsEXT)
            result = call->fn->vkWriteSamplerDescriptorsEXT(call->conn->device, n, samplers, out);
        else if (!sampler && call->fn->vkWriteResourceDescriptorsEXT)
            result = call->fn->vkWriteResourceDescriptorsEXT(call->conn->device, n, resources, out);
    }
    if (d->error) {
        mvk_malformed(call, "descriptor writes");
        return;
    }
    if (pa && result == VK_SUCCESS) {
#ifdef __linux__
        /* Compact the driver's aligned output slots, then validate and commit
         * the entire contiguous batch under one window lock. */
        size_t total = 0;
        for (uint32_t i = 0; i < n; i++) {
            memmove(bytes + total, out[i].address, out[i].size);
            total += out[i].size;
        }
        if (!call->conn->vram_types || !mvk_vram_write(call->conn, pa, bytes, total))
            result = VK_ERROR_MEMORY_MAP_FAILED;
#else
        result = VK_ERROR_FEATURE_NOT_PRESENT;
#endif
    }
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_u32(e, (uint32_t)result);
    if (!pa && result == VK_SUCCESS)
        for (uint32_t i = 0; i < n; i++)
            mvk_put_bytes(e, out[i].address, out[i].size);
    mvk_reply_end(call);
}

static void signal_semaphore(MvkCall *call)
{
    VkSemaphoreSignalInfo info;
    mvk_get_VkSemaphoreSignalInfo(&call->in, &info);
    VkResult result = call->in.error || !call->conn->device ? VK_ERROR_DEVICE_LOST
                     : call->fn->vkSignalSemaphore(call->conn->device, &info);
    if (result == VK_SUCCESS && call->conn->mirror_count) {
        uint32_t hi = call->conn->mirror_hi;
        if (hi > MVK_MIRRORS)
            hi = MVK_MIRRORS;
        for (uint32_t i = 0; i < hi; i++) {
            if (call->conn->mirrors[i].semaphore == info.semaphore) {
                bool wake = false;
                mirror_publish(call->conn, i, info.value, &wake);
                if (wake || __atomic_load_n(&call->conn->header->wait_events, __ATOMIC_SEQ_CST))
                    notify_semaphore_events(call->conn);
                if (info.value > call->conn->mirrors[i].target)
                    call->conn->mirrors[i].target = info.value;
                break;
            }
        }
    }
    if (call->header.reply == MVK_NO_REPLY)
        mvk_check(call, result, "vkSignalSemaphore");
    else
        reply_result(call, result);
}

static void event_op(MvkCall *call, int op)
{
    VkEvent event = (VkEvent)mvk_get_handle(&call->in, 0);
    VkDevice device = call->conn->device;
    if (!device)
        return;
    if (op == MVK_OP_EVENT_STATUS)
        reply_result(call, call->fn->vkGetEventStatus(device, event));
    else if (op == MVK_OP_SET_EVENT)
        call->fn->vkSetEvent(device, event);
    else
        call->fn->vkResetEvent(device, event);
}

/* ------------------------------------------------------------------ descriptors and queries. */

static void allocate_descriptor_sets(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkDescriptorSetAllocateInfo info;
    mvk_get_VkDescriptorSetAllocateInfo(d, &info);
    uint32_t n = info.descriptorSetCount;
    uint64_t *ids = mvk_alloc(d, sizeof(uint64_t) * (n ? n : 1));
    for (uint32_t i = 0; i < n && !d->error; i++) {
        ids[i] = mvk_get_u64(d);
        if (!d->error && !table_chunk(c, ids[i], true)) {
            if (call->header.reply != MVK_NO_REPLY)
                reply_result(call, VK_ERROR_OUT_OF_HOST_MEMORY);
            return;
        }
    }
    if (!d->error && !reverse_reserve(c, n)) {
        if (call->header.reply != MVK_NO_REPLY)
            reply_result(call, VK_ERROR_OUT_OF_HOST_MEMORY);
        return;
    }
    VkDescriptorSet *sets = mvk_alloc(d, sizeof(VkDescriptorSet) * (n ? n : 1));
    VkResult result = d->error || !c->device ? VK_ERROR_INITIALIZATION_FAILED
                                             : c->fn.vkAllocateDescriptorSets(c->device, &info, sets);
    if (result == VK_SUCCESS)
        for (uint32_t i = 0; i < n; i++)
            bind(c, ids[i], (uint64_t)sets[i]);
    /* Older callers may still enqueue allocations without a reply slot. */
    if (call->header.reply == MVK_NO_REPLY)
        mvk_check(call, result, "vkAllocateDescriptorSets");
    else
        reply_result(call, result);
}

static void free_descriptor_sets(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkDescriptorPool pool = (VkDescriptorPool)mvk_get_handle(d, 0);
    uint32_t n = mvk_get_u32(d);
    VkDescriptorSet *sets = mvk_alloc(d, sizeof(VkDescriptorSet) * (n ? n : 1));
    uint64_t *ids = mvk_alloc(d, sizeof(uint64_t) * (n ? n : 1));
    for (uint32_t i = 0; i < n && !d->error; i++) {
        ids[i] = mvk_get_u64(d);
        sets[i] = (VkDescriptorSet)lookup(c, ids[i]);
    }
    VkResult result = d->error ? VK_ERROR_INITIALIZATION_FAILED
                      : !c->device ? VK_ERROR_DEVICE_LOST
                                   : c->fn.vkFreeDescriptorSets(c->device, pool, n, sets);
    if (result == VK_SUCCESS)
        for (uint32_t i = 0; i < n; i++)
            bind(c, ids[i], 0);
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void reset_descriptor_pool(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkDescriptorPool pool = (VkDescriptorPool)mvk_get_handle(d, 0);
    VkResult result = d->error ? VK_ERROR_INITIALIZATION_FAILED
                      : !call->conn->device ? VK_ERROR_DEVICE_LOST
                                            : call->fn->vkResetDescriptorPool(call->conn->device, pool, 0);
    if (call->header.reply != MVK_NO_REPLY)
        reply_result(call, result);
}

static void query_pool_results(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkQueryPool pool = (VkQueryPool)mvk_get_handle(d, 0);
    uint32_t first = mvk_get_u32(d), count = mvk_get_u32(d);
    uint64_t size = mvk_get_u64(d), stride = mvk_get_u64(d);
    uint32_t flags = mvk_get_u32(d);
    MvkEncoder *e = mvk_reply_begin(call);
    void *data = size <= call->header.reply_size ? mvk_alloc(d, size) : nullptr;
    VkResult result = data && call->conn->device
                          ? call->fn->vkGetQueryPoolResults(call->conn->device, pool, first, count, size, data, stride, flags)
                          : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u32(e, (uint32_t)result);
    mvk_put_blob(e, data, data ? size : 0);
    mvk_reply_end(call);
}

/* ------------------------------------------------------------------ persistent shader objects. */

#define SHADER_BINARY_LIMIT (16u << 20)

typedef struct MvkShaderCache {
    uint8_t device_key[32];
    struct {
        uint64_t handle;
        uint8_t digest[32];
    } *layouts;
    size_t count, capacity;
} MvkShaderCache;

static void shader_cache_init(MvkConnection *c, const void *settings, size_t size)
{
    const char *enabled = getenv("MIME_VK_SHADER_DISK_CACHE");
    if (!enabled || strcmp(enabled, "1") || !c->fn.vkGetPhysicalDeviceProperties2 || !c->fn.vkGetShaderBinaryDataEXT ||
        !c->vm || !c->vm->paths || !c->vm->paths->cache[0])
        return;
    VkPhysicalDeviceShaderObjectPropertiesEXT binary = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_PROPERTIES_EXT};
    VkPhysicalDeviceIDProperties ids = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, &binary};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ids};
    c->fn.vkGetPhysicalDeviceProperties2(c->physical_device, &props);
    if (!memcmp(binary.shaderBinaryUUID, (uint8_t[VK_UUID_SIZE]){}, VK_UUID_SIZE))
        return;
    MvkShaderCache *cache = calloc(1, sizeof(*cache));
    if (!cache)
        return;
    MimeSha256 sha;
    mime_sha256_init(&sha);
    static const char version[] = "Mime shader objects v1";
    mime_sha256_update(&sha, version, sizeof(version));
    mime_sha256_update(&sha, ids.deviceUUID, sizeof(ids.deviceUUID));
    mime_sha256_update(&sha, ids.driverUUID, sizeof(ids.driverUUID));
    mime_sha256_update(&sha, binary.shaderBinaryUUID, sizeof(binary.shaderBinaryUUID));
    mime_sha256_update(&sha, &binary.shaderBinaryVersion, sizeof(binary.shaderBinaryVersion));
    mime_sha256_update(&sha, &props.properties.driverVersion, sizeof(props.properties.driverVersion));
    mime_sha256_update(&sha, settings, size);
    mime_sha256_final(&sha, cache->device_key);
    c->shader_cache = cache;
}

static void shader_cache_close(MvkConnection *c)
{
    if (c->shader_cache) {
        free(c->shader_cache->layouts);
        free(c->shader_cache);
        c->shader_cache = nullptr;
    }
}

static size_t shader_layout_index(const MvkShaderCache *cache, uint64_t handle)
{
    size_t i = 0;
    while (i < cache->count && cache->layouts[i].handle != handle)
        i++;
    return i;
}

/* The generated calls use the same payload but do not return driver status. */
static VkResult checked_pool_or_layout(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    MvkConnection *c = call->conn;
    VkDevice device = (VkDevice)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t op = call->header.op;
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (op == MVK_OP_vkDestroyDescriptorSetLayout) {
        uint64_t id = mvk_get_u64(d);
        VkDescriptorSetLayout layout = (VkDescriptorSetLayout)lookup(c, id);
        if (!d->error && device && layout && call->fn->vkDestroyDescriptorSetLayout) {
            call->fn->vkDestroyDescriptorSetLayout(device, layout, nullptr);
            mvk_forget(c, (uint64_t)layout);
            bind(c, id, 0);
            result = VK_SUCCESS;
        }
    } else if (mvk_get_u32(d) && !d->error && device) {
        if (op == MVK_OP_vkCreateCommandPool) {
            VkCommandPoolCreateInfo info;
            mvk_get_VkCommandPoolCreateInfo(d, &info);
            uint64_t id = mvk_get_u64(d);
            if (!d->error && (!table_chunk(c, id, true) || !reverse_reserve(c, 1)))
                result = VK_ERROR_OUT_OF_HOST_MEMORY;
            else if (!d->error && call->fn->vkCreateCommandPool) {
                VkCommandPool pool = VK_NULL_HANDLE;
                result = call->fn->vkCreateCommandPool(device, &info, nullptr, &pool);
                if (result == VK_SUCCESS) {
                    bind(c, id, (uint64_t)pool);
                    mvk_track(c, (uint64_t)pool, MVK_KIND_VkCommandPool);
                }
            }
        } else {
            VkDescriptorSetLayoutCreateInfo info;
            mvk_get_VkDescriptorSetLayoutCreateInfo(d, &info);
            uint64_t id = mvk_get_u64(d);
            if (!d->error && !table_chunk(c, id, true))
                result = VK_ERROR_OUT_OF_HOST_MEMORY;
            else if (!d->error && call->fn->vkCreateDescriptorSetLayout) {
                VkDescriptorSetLayout layout = VK_NULL_HANDLE;
                result = call->fn->vkCreateDescriptorSetLayout(device, &info, nullptr, &layout);
                if (result == VK_SUCCESS) {
                    bind(c, id, (uint64_t)layout);
                    mvk_track(c, (uint64_t)layout, MVK_KIND_VkDescriptorSetLayout);
                }
            }
        }
    }
    reply_result(call, result);
    return result;
}

static void shader_layout_create(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkShaderCache *cache = c->shader_cache;
    MvkDecoder d = call->in;
    if (call->header.reply == MVK_NO_REPLY)
        mvk_generated_commands[call->header.op](call);
    else if (checked_pool_or_layout(call) != VK_SUCCESS)
        return;
    if (call->in.error || d.p == call->in.p)
        return;

    mvk_get_u64(&d); /* device id */
    if (!mvk_get_u32(&d))
        return;
    const uint8_t *start = d.p;
    VkDescriptorSetLayoutCreateInfo info;
    mvk_get_VkDescriptorSetLayoutCreateInfo(&d, &info);
    size_t size = d.p - start;
    uint64_t handle = table_get(c, mvk_get_u64(&d));
    if (d.error || !handle || d.p != call->in.p || (info.bindingCount && !info.pBindings))
        return;
    size_t i = shader_layout_index(cache, handle);
    if (i < cache->count)
        cache->layouts[i] = cache->layouts[--cache->count];
    /* Keep content-only encodings. An immutable sampler's wire id can be recycled. */
    const VkBaseInStructure *next = info.pNext;
    if (next && (next->sType != VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO || next->pNext))
        return;
    for (uint32_t j = 0; j < info.bindingCount; j++)
        if (info.pBindings[j].pImmutableSamplers)
            return;
    if (cache->count == cache->capacity) {
        size_t capacity = cache->capacity ? cache->capacity * 2 : 16;
        void *layouts = realloc(cache->layouts, capacity * sizeof(*cache->layouts));
        if (!layouts)
            return;
        cache->layouts = layouts;
        cache->capacity = capacity;
    }
    i = cache->count++;
    cache->layouts[i].handle = handle;
    MimeSha256 sha;
    mime_sha256_init(&sha);
    mime_sha256_update(&sha, start, size);
    mime_sha256_final(&sha, cache->layouts[i].digest);
}

static void shader_layout_destroy(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkShaderCache *cache = c->shader_cache;
    MvkDecoder d = call->in;
    mvk_get_u64(&d); /* device id */
    uint64_t handle = table_get(c, mvk_get_u64(&d));
    if (call->header.reply == MVK_NO_REPLY)
        mvk_generated_commands[call->header.op](call);
    else if (checked_pool_or_layout(call) != VK_SUCCESS)
        return;
    if (!d.error && !call->in.error && handle) {
        size_t i = shader_layout_index(cache, handle);
        if (i < cache->count)
            cache->layouts[i] = cache->layouts[--cache->count];
    }
}

static bool shader_cache_key(const MvkShaderCache *cache, const VkShaderCreateInfoEXT *info, uint8_t key[32])
{
    if (info->pNext || info->codeType != VK_SHADER_CODE_TYPE_SPIRV_EXT || (info->flags & VK_SHADER_CREATE_LINK_STAGE_BIT_EXT) ||
        !info->pCode || !info->pName || (info->setLayoutCount && !info->pSetLayouts) ||
        (info->pushConstantRangeCount && !info->pPushConstantRanges))
        return false;
    MimeSha256 sha;
    mime_sha256_init(&sha);
    mime_sha256_update(&sha, cache->device_key, sizeof(cache->device_key));
    uint32_t fields[] = {info->flags, info->stage, info->nextStage, info->setLayoutCount, info->pushConstantRangeCount};
    mime_sha256_update(&sha, fields, sizeof(fields));
    mime_sha256_update(&sha, &info->codeSize, sizeof(info->codeSize));
    mime_sha256_update(&sha, info->pCode, info->codeSize);
    mime_sha256_update(&sha, info->pName, strlen(info->pName) + 1);
    for (uint32_t i = 0; i < info->setLayoutCount; i++) {
        size_t index = shader_layout_index(cache, (uint64_t)info->pSetLayouts[i]);
        if (index == cache->count)
            return false;
        mime_sha256_update(&sha, cache->layouts[index].digest, sizeof(cache->layouts[index].digest));
    }
    for (uint32_t i = 0; i < info->pushConstantRangeCount; i++) {
        const VkPushConstantRange *range = &info->pPushConstantRanges[i];
        uint32_t values[] = {range->stageFlags, range->offset, range->size};
        mime_sha256_update(&sha, values, sizeof(values));
    }
    const VkSpecializationInfo *spec = info->pSpecializationInfo;
    if (spec) {
        if ((spec->mapEntryCount && !spec->pMapEntries) || (spec->dataSize && !spec->pData))
            return false;
        mime_sha256_update(&sha, &spec->mapEntryCount, sizeof(spec->mapEntryCount));
        mime_sha256_update(&sha, &spec->dataSize, sizeof(spec->dataSize));
        for (uint32_t i = 0; i < spec->mapEntryCount; i++) {
            const VkSpecializationMapEntry *entry = &spec->pMapEntries[i];
            mime_sha256_update(&sha, &entry->constantID, sizeof(entry->constantID));
            mime_sha256_update(&sha, &entry->offset, sizeof(entry->offset));
            mime_sha256_update(&sha, &entry->size, sizeof(entry->size));
        }
        if (spec->dataSize)
            mime_sha256_update(&sha, spec->pData, spec->dataSize);
    }
    mime_sha256_final(&sha, key);
    return true;
}

static void shader_binary_digest(const void *data, size_t size, uint8_t digest[32])
{
    MimeSha256 sha;
    mime_sha256_init(&sha);
    mime_sha256_update(&sha, data, size);
    mime_sha256_final(&sha, digest);
}

static void *shader_cache_read(const char *path, size_t *size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return nullptr;
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        close(fd);
        return nullptr;
    }
    struct stat st;
    void *data = nullptr;
    uint8_t expected[32], actual[32];
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_size > (off_t)sizeof(expected) &&
        st.st_size <= SHADER_BINARY_LIMIT + (off_t)sizeof(expected) &&
        fread(expected, 1, sizeof(expected), file) == sizeof(expected)) {
        *size = (size_t)st.st_size - sizeof(expected);
        data = malloc(*size);
        if (data) {
            bool valid = fread(data, 1, *size, file) == *size;
            if (valid) {
                shader_binary_digest(data, *size, actual);
                valid = !memcmp(expected, actual, sizeof(expected));
            }
            if (!valid) {
                free(data);
                data = nullptr;
            }
        }
    }
    fclose(file);
    return data;
}

static void shader_cache_write(const char *path, const void *data, size_t size)
{
    char temporary[MIME_PATH_MAX + sizeof(".XXXXXX")];
    snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path);
    int fd = mkstemp(temporary);
    if (fd < 0)
        return;
    FILE *file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        unlink(temporary);
        return;
    }
    uint8_t digest[32];
    shader_binary_digest(data, size, digest);
    bool wrote = fwrite(digest, 1, sizeof(digest), file) == sizeof(digest) && fwrite(data, 1, size, file) == size;
    if (fclose(file) || !wrote || rename(temporary, path))
        unlink(temporary);
}

/* ------------------------------------------------------------------ pipelines and shaders created aside. */

/*
 * pipeline compilation takes milliseconds; shader creation takes 1 to 2 ms each. executing them in ring order
 * delayed a browser first frame by 70 ms across dozens of shaders. decode on the connection thread so handle
 * lookups stay ordered, then run driver calls in a worker pool. bind ids on completion; lookups wait only for
 * the needed creation. destruction waits for all earlier creations that may use the object.
 */
typedef struct MvkJob {
    struct MvkJob *next, *prev; /* connection list in call order. */
    struct MvkJob *queued; /* worker pool list. */
    MvkConnection *conn;
    uint64_t serial;
    uint32_t op;
    VkDevice device;
    VkPipelineCache cache;
    uint32_t count;
    void *infos;
    uint64_t *ids;
    VkPipeline *pipelines; /* shader handles from one creation, all the same size. */
    MvkD12HostStage *d12_stages;
    uint32_t d12_stage_count;
    bool libraries; /* linked pipeline libraries must survive until creation finishes. */
    bool cached_shader;
    uint8_t shader_key[32];
    VkResult result;
    volatile int done;
    int users;    /* recording waiters, updated under job_lock; the last waiter frees it. */
    bool retired; /* finished and unlinked; the last user frees it. */
    uint8_t *memory; /* copied call followed by its decoding arena. */
} MvkJob;

/* worker driver time since the last dump: shaders, graphics pipelines and compute pipelines. */
static struct {
    uint64_t creations, ns;
} g_job_stats[3];

static pthread_mutex_t g_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pool_work = PTHREAD_COND_INITIALIZER;
static MvkJob *g_pool_first, *g_pool_last;
static uint32_t g_pool_threads;

/* Publishes the first incomplete asynchronous creation under job_lock. */
/* Called under job_lock. Workers can finish in a different order from their serials. */
static void record_build_failure(MvkHeader *h, uint64_t serial)
{
    uint64_t seq = __atomic_load_n(&h->build_fail_seq, __ATOMIC_RELAXED);
    volatile uint64_t *slot = &h->build_fail_ring[seq & (MVK_BUILD_FAIL_SLOTS - 1)];
    uint64_t old = __atomic_load_n(slot, __ATOMIC_RELAXED);
    /* A reader that sees the replacement must also see the eviction, even before seq advances. */
    if (old > __atomic_load_n(&h->build_fail_floor, __ATOMIC_RELAXED))
        __atomic_store_n(&h->build_fail_floor, old, __ATOMIC_RELEASE);
    __atomic_store_n(slot, serial, __ATOMIC_RELEASE);
    if (serial > __atomic_load_n(&h->build_failed, __ATOMIC_RELAXED))
        __atomic_store_n(&h->build_failed, serial, __ATOMIC_RELEASE);
    __atomic_store_n(&h->build_fail_seq, seq + 1, __ATOMIC_RELEASE);
}

static void show_building(MvkConnection *c)
{
    MvkJob *job = c->jobs;
    while (job && __atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
        job = job->next;
    __atomic_store_n(&c->header->building, job ? job->serial : 0, __ATOMIC_RELEASE);
}

static void add_job(MvkConnection *c, MvkJob *job, uint64_t serial)
{
    job->serial = serial;
    pthread_mutex_lock(&c->job_lock);
    job->prev = c->last_job;
    if (c->last_job)
        c->last_job->next = job;
    else
        __atomic_store_n(&c->jobs, job, __ATOMIC_RELEASE);
    c->last_job = job;
    show_building(c);
    pthread_mutex_unlock(&c->job_lock);
}

/*
 * MIME_VK_DUMP_SPIRV=<dir> keeps every shader module a guest makes, named by its handle, and writes the modules of each
 * pipeline to jobs.log before the driver compiles it, so a driver crash names its shaders.
 */
static const char *g_spirv_dump;
static PFN_vkCreateShaderModule g_create_module;
static uint32_t g_dump_serial;

static void dump_words(const char *name, const void *code, size_t size)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.spv", g_spirv_dump, name);
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(code, 1, size, f);
        fclose(f);
    }
}

static VkResult VKAPI_CALL dump_create_module(VkDevice device, const VkShaderModuleCreateInfo *info,
                                              const VkAllocationCallbacks *allocator, VkShaderModule *module)
{
    VkResult result = g_create_module(device, info, allocator, module);
    if (result == VK_SUCCESS) {
        char name[32];
        snprintf(name, sizeof(name), "m%016llx", (unsigned long long)*module);
        dump_words(name, info->pCode, info->codeSize);
    }
    return result;
}

static void dump_hook(MvkConnection *c)
{
    if (!g_spirv_dump)
        g_spirv_dump = getenv("MIME_VK_DUMP_SPIRV");
    if (!g_spirv_dump || !c->fn.vkCreateShaderModule || c->fn.vkCreateShaderModule == dump_create_module)
        return;
    g_create_module = c->fn.vkCreateShaderModule;
    c->fn.vkCreateShaderModule = dump_create_module;
}

static void dump_stage(FILE *log, uint32_t job, uint32_t index, const VkPipelineShaderStageCreateInfo *stage)
{
    if (stage->module) {
        fprintf(log, " stage %#x m%016llx", stage->stage, (unsigned long long)stage->module);
        return;
    }
    for (const VkBaseInStructure *next = stage->pNext; next; next = next->pNext)
        if (next->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
            const VkShaderModuleCreateInfo *inline_module = (const VkShaderModuleCreateInfo *)next;
            char name[32];
            snprintf(name, sizeof(name), "j%u-%u", job, index);
            dump_words(name, inline_module->pCode, inline_module->codeSize);
            fprintf(log, " stage %#x %s", stage->stage, name);
        }
}

static void dump_job(const MvkJob *job, bool finished)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/jobs.log", g_spirv_dump);
    FILE *log = fopen(path, "a");
    if (!log)
        return;
    uint32_t serial = __atomic_fetch_add(&g_dump_serial, 1, __ATOMIC_RELAXED);
    const char *name = job->op < MVK_OP_GENERATED_COUNT ? mvk_generated_names[job->op] : "d12pipe";
    if (finished) {
        fprintf(log, "done %s of %u: %d\n", name, job->count, job->result);
        fclose(log);
        return;
    }
    fprintf(log, "start %s of %u:", name, job->count);
    uint32_t index = 0;
    for (uint32_t i = 0; i < job->count; i++) {
        if (job->op == MVK_OP_vkCreateGraphicsPipelines || job->op == MVK_OP_D12_CREATE_GRAPHICS_PIPELINE) {
            const VkGraphicsPipelineCreateInfo *info = (const VkGraphicsPipelineCreateInfo *)job->infos + i;
            for (uint32_t k = 0; k < info->stageCount; k++)
                dump_stage(log, serial, index++, &info->pStages[k]);
        } else if (job->op == MVK_OP_vkCreateComputePipelines || job->op == MVK_OP_D12_CREATE_COMPUTE_PIPELINE) {
            dump_stage(log, serial, index++, &((const VkComputePipelineCreateInfo *)job->infos + i)->stage);
        } else {
            const VkShaderCreateInfoEXT *info = (const VkShaderCreateInfoEXT *)job->infos + i;
            char name[32];
            snprintf(name, sizeof(name), "j%u-%u", serial, index++);
            dump_words(name, info->pCode, info->codeSize);
            fprintf(log, " shader %#x %s", info->stage, name);
        }
        fprintf(log, " |");
    }
    fprintf(log, "\n");
    fclose(log);
}

static VkResult create_cached_shader(MvkJob *job)
{
    MvkConnection *c = job->conn;
    const MvkDispatch *fn = &c->fn;
    const VkShaderCreateInfoEXT *info = job->infos;
    VkShaderEXT *shader = (VkShaderEXT *)job->pipelines;
    char dir[MIME_PATH_MAX], path[MIME_PATH_MAX], hex[sizeof(job->shader_key) * 2 + 1];
    for (size_t i = 0; i < sizeof(job->shader_key); i++)
        snprintf(hex + 2 * i, 3, "%02x", job->shader_key[i]);
    int n = snprintf(dir, sizeof(dir), "%s/vulkan-shaders", c->vm->paths->cache);
    if (n < 0 || (size_t)n >= sizeof(dir))
        return fn->vkCreateShadersEXT(job->device, 1, info, nullptr, shader);
    n = snprintf(path, sizeof(path), "%s/%s", dir, hex);
    if (n < 0 || (size_t)n >= sizeof(path))
        return fn->vkCreateShadersEXT(job->device, 1, info, nullptr, shader);

    size_t size = 0;
    void *data = shader_cache_read(path, &size);
    if (data) {
        VkShaderCreateInfoEXT binary = *info;
        binary.codeType = VK_SHADER_CODE_TYPE_BINARY_EXT;
        binary.codeSize = size;
        binary.pCode = data;
        VkResult result = fn->vkCreateShadersEXT(job->device, 1, &binary, nullptr, shader);
        free(data);
        if (result == VK_SUCCESS) {
            MhpCount(c->profile, "shader_cache_hits", 1);
            return result;
        }
        MhpCount(c->profile, "shader_cache_rejected", 1);
    }
    MhpCount(c->profile, "shader_cache_misses", 1);
    VkResult result = fn->vkCreateShadersEXT(job->device, 1, info, nullptr, shader);
    if (result != VK_SUCCESS || fn->vkGetShaderBinaryDataEXT(job->device, *shader, &size, nullptr) != VK_SUCCESS ||
        !size || size > SHADER_BINARY_LIMIT)
        return result;
    data = malloc(size);
    if (data) {
        if (fn->vkGetShaderBinaryDataEXT(job->device, *shader, &size, data) == VK_SUCCESS && size && mime_mkdir_p(dir, 0700))
            shader_cache_write(path, data, size);
        free(data);
    }
    return result;
}

/* runs creation on a worker, or on a caller that needs the result before a worker starts. */
static void run_job(MvkJob *job)
{
    {
        const MvkDispatch *fn = &job->conn->fn;
        if (g_spirv_dump)
            dump_job(job, false);
        uint64_t began = mime_now_ns();
        if (job->cached_shader)
            job->result = create_cached_shader(job);
        else if (job->op == MVK_OP_vkCreateShadersEXT)
            job->result = fn->vkCreateShadersEXT(job->device, job->count, job->infos, nullptr, (VkShaderEXT *)job->pipelines);
        else if (job->op == MVK_OP_vkCreateGraphicsPipelines)
            job->result = fn->vkCreateGraphicsPipelines(job->device, job->cache, job->count, job->infos, nullptr,
                                                        job->pipelines);
        else if (job->op == MVK_OP_D12_CREATE_GRAPHICS_PIPELINE)
            job->result = mvk_d12pipe_graphics(job->conn, job->device, job->cache, job->infos, job->d12_stage_count,
                                               job->d12_stages, job->ids[0], job->pipelines);
        else if (job->op == MVK_OP_D12_CREATE_COMPUTE_PIPELINE)
            job->result = mvk_d12pipe_compute(job->conn, job->device, job->cache, job->infos, job->d12_stages,
                                              job->pipelines);
        else
            job->result = fn->vkCreateComputePipelines(job->device, job->cache, job->count, job->infos, nullptr,
                                                       job->pipelines);
        if (g_spirv_dump)
            dump_job(job, true);
        MvkConnection *c = job->conn;
        uint64_t took = mime_now_ns() - began;
        int kind = job->op == MVK_OP_vkCreateShadersEXT ? 0
                   : (job->op == MVK_OP_vkCreateGraphicsPipelines || job->op == MVK_OP_D12_CREATE_GRAPHICS_PIPELINE) ? 1
                                                                                                                     : 2;
        __atomic_fetch_add(&g_job_stats[kind].creations, job->count, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_job_stats[kind].ns, took, __ATOMIC_RELAXED);
        if (took > 2000000)
            mime_debug("vulkan: connection %u: %s of %u took %llu us", c->index,
                       job->op < MVK_OP_GENERATED_COUNT ? mvk_generated_names[job->op] : "d12pipe", job->count,
                       (unsigned long long)(took / 1000));
        pthread_mutex_lock(&c->job_lock);
        if (job->result != VK_SUCCESS)
            record_build_failure(c->header, job->serial);
        __atomic_store_n(&job->done, 1, __ATOMIC_RELEASE);
        __atomic_add_fetch(&c->jobs_finished, 1, __ATOMIC_RELEASE);
        show_building(c);
        pthread_cond_broadcast(&c->job_done);
        pthread_mutex_unlock(&c->job_lock);
    }
}

/* claims an unstarted creation for the waiting caller. */
static bool take_job(MvkJob *job)
{
    bool found = false;
    pthread_mutex_lock(&g_pool_lock);
    MvkJob *previous = nullptr;
    for (MvkJob *j = g_pool_first; j; previous = j, j = j->queued) {
        if (j != job)
            continue;
        if (previous)
            previous->queued = j->queued;
        else
            g_pool_first = j->queued;
        if (g_pool_last == j)
            g_pool_last = previous;
        found = true;
        break;
    }
    pthread_mutex_unlock(&g_pool_lock);
    return found;
}

static void *pool_main(void *arg)
{
    (void)arg;
    mime_set_thread_name("mime-pipelines");
#ifndef __APPLE__
    setpriority(PRIO_PROCESS, 0, 2);
#endif
    for (;;) {
        pthread_mutex_lock(&g_pool_lock);
        while (!g_pool_first)
            pthread_cond_wait(&g_pool_work, &g_pool_lock);
        MvkJob *job = g_pool_first;
        g_pool_first = job->queued;
        if (!g_pool_first)
            g_pool_last = nullptr;
        pthread_mutex_unlock(&g_pool_lock);
        run_job(job);
    }
    return nullptr;
}

static void pool_push(MvkJob *job)
{
    pthread_mutex_lock(&g_pool_lock);
    if (!g_pool_threads) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        long want = cpus > 4 ? cpus - 4 : 2;
        g_pool_threads = (uint32_t)(want < 12 ? want : 12);
        for (uint32_t i = 0; i < g_pool_threads; i++) {
            pthread_t thread;
            pthread_create(&thread, nullptr, pool_main, nullptr);
            pthread_detach(thread);
        }
    }
    job->queued = nullptr;
    if (g_pool_last)
        g_pool_last->queued = job;
    else
        g_pool_first = job;
    g_pool_last = job;
    pthread_cond_signal(&g_pool_work);
    pthread_mutex_unlock(&g_pool_lock);
}

/* binds completed ids and releases the creation. */
static void finish_job(MvkConnection *c, MvkJob *job)
{
    /* bind before unlinking so recording workers always find the handle or its pending creation. */
    for (uint32_t i = 0; i < job->count; i++) {
        bind(c, job->ids[i], (uint64_t)job->pipelines[i]);
        mvk_track(c, (uint64_t)job->pipelines[i], job->op == MVK_OP_vkCreateShadersEXT ? MVK_KIND_VkShaderEXT : MVK_KIND_VkPipeline);
    }
    if (job->result != VK_SUCCESS) {
      const char *name = job->op < MVK_OP_GENERATED_COUNT
        ? mvk_generated_names[job->op] : "d12pipe";
      mime_warn("vulkan: %s failed: %d", name, job->result);
    }
    pthread_mutex_lock(&c->job_lock);
    if (job->prev)
        job->prev->next = job->next;
    else
        __atomic_store_n(&c->jobs, job->next, __ATOMIC_RELEASE);
    if (job->next)
        job->next->prev = job->prev;
    else
        c->last_job = job->prev;
    bool in_use = job->users > 0;
    job->retired = in_use;
    pthread_mutex_unlock(&c->job_lock);
    if (!in_use) {
        free(job->memory);
        free(job);
    }
}

static void wait_job(MvkConnection *c, MvkJob *job)
{
    if (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE) && take_job(job))
        run_job(job);
    pthread_mutex_lock(&c->job_lock);
    while (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
        pthread_cond_wait(&c->job_done, &c->job_lock);
    pthread_mutex_unlock(&c->job_lock);
    finish_job(c, job);
}

/* binds all completed creations. */
static void reap_jobs(MvkConnection *c)
{
    for (MvkJob *job = c->jobs, *next; job; job = next) {
        next = job->next;
        if (__atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
            finish_job(c, job);
    }
}

static void drain_jobs(MvkConnection *c)
{
    while (c->jobs)
        wait_job(c, c->jobs);
}

static uint64_t await_id(MvkConnection *c, uint64_t id)
{
    for (MvkJob *job = c->jobs; job; job = job->next)
        for (uint32_t i = 0; i < job->count; i++)
            if (job->ids[i] == id) {
                wait_job(c, job);
                return table_get(c, id);
            }
    return 0;
}

/* recording workers wait for the requested creation or its completed handle binding. */
static uint64_t await_id_aside(MvkConnection *c, uint64_t id)
{
    uint64_t handle = 0;
    pthread_mutex_lock(&c->job_lock);
    for (MvkJob *job = c->jobs; job && !handle; job = job->next)
        for (uint32_t i = 0; i < job->count; i++)
            if (job->ids[i] == id) {
                job->users++;
                if (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) {
                    /* run an unstarted job here, releasing the lock workers need to report completion. */
                    pthread_mutex_unlock(&c->job_lock);
                    if (take_job(job))
                        run_job(job);
                    pthread_mutex_lock(&c->job_lock);
                }
                while (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
                    pthread_cond_wait(&c->job_done, &c->job_lock);
                handle = (uint64_t)job->pipelines[i];
                if (--job->users == 0 && job->retired) {
                    /* the connection finished this job during use; the last user frees it. */
                    pthread_mutex_unlock(&c->job_lock);
                    free(job->memory);
                    free(job);
                    return handle ? handle : table_get(c, id);
                }
                break;
            }
    pthread_mutex_unlock(&c->job_lock);
    return handle ? handle : table_get(c, id);
}

static bool links_libraries(const void *next)
{
    for (const VkBaseInStructure *s = next; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR)
            return true;
    return false;
}

/* vkCreateGraphicsPipelines, vkCreateComputePipelines and vkCreateShadersEXT, decoded here and run by the pool. */
static void create_pipelines_aside(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint32_t op = call->header.op;
    bool graphics = op == MVK_OP_vkCreateGraphicsPipelines, shaders = op == MVK_OP_vkCreateShadersEXT;
    size_t size = (size_t)(call->in.end - call->in.start), arena = size * 8 + 65536;
    MvkJob *job = calloc(1, sizeof(*job));
    uint8_t *memory = job ? malloc(size + arena) : nullptr;
    if (!memory) {
        mvk_check(call, VK_ERROR_OUT_OF_HOST_MEMORY, mvk_generated_names[op]);
        goto reject;
    }
    memcpy(memory, call->in.start, size);
    MvkDecoder d = {memory, memory, memory + size, 0, c, memory + size, 0, arena};
    job->conn = c;
    job->op = op;
    job->memory = memory;
    job->device = (VkDevice)mvk_get_handle(&d, 1);
    if (!shaders)
        job->cache = (VkPipelineCache)mvk_get_handle(&d, 0);
    job->count = mvk_get_u32(&d);
    size_t info_size = shaders ? sizeof(VkShaderCreateInfoEXT)
                       : graphics ? sizeof(VkGraphicsPipelineCreateInfo) : sizeof(VkComputePipelineCreateInfo);
    if (mvk_get_u32(&d)) {
        job->infos = mvk_alloc(&d, (size_t)job->count * info_size);
        for (uint32_t i = 0; job->infos && i < job->count; i++) {
            if (shaders) {
                mvk_get_VkShaderCreateInfoEXT(&d, &((VkShaderCreateInfoEXT *)job->infos)[i]);
            } else if (graphics) {
                VkGraphicsPipelineCreateInfo *info = &((VkGraphicsPipelineCreateInfo *)job->infos)[i];
                mvk_get_VkGraphicsPipelineCreateInfo(&d, info);
                job->libraries |= links_libraries(info->pNext);
            } else {
                mvk_get_VkComputePipelineCreateInfo(&d, &((VkComputePipelineCreateInfo *)job->infos)[i]);
            }
        }
    }
    job->ids = mvk_alloc(&d, sizeof(uint64_t) * job->count);
    job->pipelines = mvk_alloc(&d, sizeof(VkPipeline) * job->count);
    for (uint32_t i = 0; job->ids && i < job->count; i++)
        job->ids[i] = mvk_get_u64(&d);
    if (d.error || !job->device || !job->count || !job->infos || !job->ids || !job->pipelines) {
        mvk_malformed(call, mvk_generated_names[op]);
        goto reject;
    }
    if (shaders ? !c->fn.vkCreateShadersEXT : graphics ? !c->fn.vkCreateGraphicsPipelines : !c->fn.vkCreateComputePipelines) {
        mvk_unsupported(call, mvk_generated_names[op]);
        goto reject;
    }
    if (c->shader_cache && shaders && job->count == 1)
        job->cached_shader = shader_cache_key(c->shader_cache, job->infos, job->shader_key);
    /* the ids may be those of pipelines destroyed before: their lookups now wait for this creation. */
    for (uint32_t i = 0; i < job->count; i++)
        table_set(c, job->ids[i], 0);
    add_job(c, job, call->header.serial);
    pool_push(job);
    return;

reject:
    /* No worker will publish this failure. Do it before connection_main
     * can advance done past the rejected graphics creation. */
    if (graphics) {
        pthread_mutex_lock(&c->job_lock);
        record_build_failure(c->header, call->header.serial);
        pthread_mutex_unlock(&c->job_lock);
    }
    free(memory);
    free(job);
}

static void get_d12_stage(MvkDecoder *d, MvkD12HostStage *s)
{
    s->h0 = mvk_get_u64(d);
    s->h1 = mvk_get_u64(d);
    s->stage = mvk_get_u32(d);
    s->vk_stage = mvk_get_u32(d);
    s->sample_count = mvk_get_u32(d);
    s->flags = mvk_get_u32(d);
    s->inf_nan_widths = mvk_get_u32(d);
    s->wave_size = mvk_get_u32(d);
    s->wave_min = mvk_get_u32(d);
    s->wave_max = mvk_get_u32(d);
    s->wave_stages = mvk_get_u32(d);
    s->binding_count = mvk_get_u32(d);
    s->binding_stride = mvk_get_u32(d);
    s->dxil_size = mvk_get_u32(d);
    s->bindings = nullptr;
    s->dxil = nullptr;
    if (s->binding_count && s->binding_stride) {
        size_t bytes = (size_t)s->binding_count * s->binding_stride;
        if (bytes / s->binding_stride != s->binding_count) {
            d->error = 1;
            return;
        }
        s->bindings = mvk_take(d, bytes, 4);
    }
    if (s->dxil_size)
        s->dxil = mvk_take(d, s->dxil_size, 4);
}

static void create_d12_pipeline_aside(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint32_t op = call->header.op;
    bool graphics = op == MVK_OP_D12_CREATE_GRAPHICS_PIPELINE;
    size_t size = (size_t)(call->in.end - call->in.start);
    size_t arena = 65536;
    MvkJob *job = calloc(1, sizeof(*job));
    uint8_t *memory = job ? malloc(size + arena) : nullptr;
    if (!memory) {
        free(job);
        mvk_check(call, VK_ERROR_OUT_OF_HOST_MEMORY, "d12pipe");
        return;
    }
    memcpy(memory, call->in.start, size);
    MvkDecoder d = {memory, memory, memory + size, 0, c, memory + size, 0, arena};
    job->conn = c;
    job->op = op;
    job->memory = memory;
    job->device = (VkDevice)mvk_get_handle(&d, 1);
    job->cache = (VkPipelineCache)mvk_get_handle(&d, 0);
    job->count = 1;
    if (graphics) {
        VkGraphicsPipelineCreateInfo *info = mvk_alloc(&d, sizeof(*info));
        if (info)
            mvk_get_VkGraphicsPipelineCreateInfo(&d, info);
        job->infos = info;
        uint32_t nstages = mvk_get_u32(&d);
        if (nstages > 8)
            d.error = 1;
        job->d12_stage_count = nstages;
        job->d12_stages = nstages ? mvk_alloc(&d, sizeof(MvkD12HostStage) * nstages) : nullptr;
        for (uint32_t i = 0; job->d12_stages && i < nstages && !d.error; i++)
            get_d12_stage(&d, &job->d12_stages[i]);
    } else {
        VkComputePipelineCreateInfo *info = mvk_alloc(&d, sizeof(*info));
        if (info)
            mvk_get_VkComputePipelineCreateInfo(&d, info);
        job->infos = info;
        job->d12_stage_count = 1;
        job->d12_stages = mvk_alloc(&d, sizeof(MvkD12HostStage));
        if (job->d12_stages && !d.error)
            get_d12_stage(&d, &job->d12_stages[0]);
    }
    job->ids = mvk_alloc(&d, sizeof(uint64_t));
    job->pipelines = mvk_alloc(&d, sizeof(VkPipeline));
    if (job->ids)
        job->ids[0] = mvk_get_u64(&d);
    if (d.error || !job->infos || !job->d12_stages || !job->ids || !job->pipelines) {
        mvk_malformed(call, "d12pipe");
        free(memory);
        free(job);
        return;
    }
    if (graphics ? !c->fn.vkCreateGraphicsPipelines : !c->fn.vkCreateComputePipelines) {
        mvk_unsupported(call, "d12pipe");
        free(memory);
        free(job);
        return;
    }
    table_set(c, job->ids[0], 0);
    mvk_d12pipe_preregister(c, job->d12_stage_count, job->d12_stages);
    add_job(c, job, call->header.serial);
    pool_push(job);
}

/* wait for pending creations before destroying resources they may use. */
static bool waits_for_jobs(MvkConnection *c, uint32_t op)
{
    switch (op) {
    case MVK_OP_vkDestroyShaderModule:
    case MVK_OP_vkDestroyPipelineCache:
    case MVK_OP_vkDestroyPipelineLayout:
    case MVK_OP_vkDestroySampler:
    case MVK_OP_vkDestroyDescriptorSetLayout:
    case MVK_OP_vkDestroyRenderPass:
    case MVK_OP_vkDestroySamplerYcbcrConversion:
    case MVK_OP_DESTROY_DEVICE:
        return true;
    case MVK_OP_vkDestroyPipeline:
        for (MvkJob *job = c->jobs; job; job = job->next)
            if (job->libraries)
                return true;
        return false;
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ watched semaphores. */

/*
 * waiting on the connection thread would block all process calls. the guest first polls timeline values, then
 * registers waits after a timeout. a watcher waits on those values and a wake semaphore for new
 * registrations. it increments header events and raises the interrupt for completed waits; the guest wakes
 * and polls again.
 */
typedef struct MvkWatch {
    VkSemaphore semaphore;
    uint64_t value;
    /* a mirror's header slot, which stays watched for the value after the one it holds; -1 for a wait. */
    int32_t slot;
    /* for a wait (slot < 0) on a mirrored semaphore, the header slot to update before counting an event. */
    int32_t notify_slot;
    /* for a lazily armed mirror (slot >= 0), stop watching once value reaches target; 0 stays persistent. */
    uint64_t target;
} MvkWatch;

/* c->watch_lock held. */
static void wake_watcher(MvkConnection *c)
{
    VkSemaphoreSignalInfo signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, c->wake, ++c->wake_value};
    VkResult result = c->fn.vkSignalSemaphore(c->device, &signal);
    if (result == VK_ERROR_DEVICE_LOST)
        publish_device_loss(c);
    pthread_cond_broadcast(&c->watch_round);
}

/* Per-round diagnostics are bounded and flushed after releasing watch_lock.
 * An unusually large registration set records omitted-stat counters explicitly. */
#define MIRROR_PROFILE_EVENTS 256

typedef struct MvkMirrorEvent {
    VkSemaphore semaphore;
    int32_t slot;
    uint64_t value, observed_ns, published_ns, get_ns, publish_ns;
    VkResult result;
    MvkMirrorSample observed, published;
} MvkMirrorEvent;

static void *watcher_main(void *arg)
{
    MvkConnection *c = arg;
    mime_set_thread_name("mime-vk-watch");
    VkSemaphore *semaphores = nullptr;
    uint64_t *values = nullptr;
    uint32_t capacity = 0;
    uint64_t seen_wake = 0;
    MvkMirrorEvent *events = c->profile ? calloc(MIRROR_PROFILE_EVENTS, sizeof(*events)) : nullptr;
    if (c->profile && !events)
        MhpCount(c->profile, "watch_event_alloc_failed", 1);
    for (;;) {
        pthread_mutex_lock(&c->watch_lock);
        while (!c->watch_stop && c->watch_count == 0) {
            seen_wake = c->wake_value;
            pthread_cond_wait(&c->watch_round, &c->watch_lock);
        }
        if (c->watch_stop) {
            pthread_mutex_unlock(&c->watch_lock);
            break;
        }
        bool need_wait = c->wake_value == seen_wake;
        uint64_t n = 0;
        if (need_wait) {
            if (c->watch_count >= capacity) {
                uint64_t wanted = ((uint64_t)c->watch_count + 1) * 2;
                if (wanted <= UINT32_MAX && wanted <= SIZE_MAX / sizeof(*semaphores) &&
                    wanted <= SIZE_MAX / sizeof(*values)) {
                    uint32_t next_cap = (uint32_t)wanted;
                    VkSemaphore *next_sems = malloc((size_t)next_cap * sizeof(*semaphores));
                    uint64_t *next_vals = next_sems ? malloc((size_t)next_cap * sizeof(*values)) : nullptr;
                    if (next_sems && next_vals) {
                        free(semaphores);
                        free(values);
                        semaphores = next_sems;
                        values = next_vals;
                        capacity = next_cap;
                    } else {
                        free(next_sems);
                        free(next_vals);
                    }
                }
            }
            if (c->watch_count >= capacity) {
                need_wait = false;
            } else {
                for (uint32_t i = 0; i < c->watch_count; i++, n++) {
                    semaphores[n] = c->watches[i].semaphore;
                    values[n] = c->watches[i].value;
                }
                semaphores[n] = c->wake;
                values[n++] = seen_wake + 1;
                c->watch_waiting = true;
            }
        } else {
            seen_wake = c->wake_value;
        }
        pthread_mutex_unlock(&c->watch_lock);

        uint64_t wait_begin = 0, wait_end = 0;
        VkResult waited = VK_SUCCESS;
        if (need_wait) {
            VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, VK_SEMAPHORE_WAIT_ANY_BIT,
                                        (uint32_t)n, semaphores, values};
            wait_begin = c->profile ? mime_now_ns() : 0;
            waited = c->fn.vkWaitSemaphores(c->device, &wait, 100000000);
            wait_end = c->profile ? mime_now_ns() : 0;
            if (waited == VK_ERROR_DEVICE_LOST)
                publish_device_loss(c);
        }

        uint32_t event_count = 0, omitted = 0;
        uint64_t lock_begin = c->profile ? mime_now_ns() : 0;
        pthread_mutex_lock(&c->watch_lock);
        uint64_t lock_end = c->profile ? mime_now_ns() : 0;
        c->watch_waiting = false;
        seen_wake = c->wake_value;
        bool reached = false;
        for (uint32_t i = 0; i < c->watch_count;) {
            uint64_t value = 0;
            VkSemaphore semaphore = c->watches[i].semaphore;
            int32_t slot = c->watches[i].slot >= 0 ? c->watches[i].slot : c->watches[i].notify_slot;
            uint64_t get_begin = c->profile ? mime_now_ns() : 0;
            VkResult got = c->fn.vkGetSemaphoreCounterValue(c->device, semaphore, &value);
            if (got == VK_ERROR_DEVICE_LOST)
                publish_device_loss(c);
            uint64_t get_end = c->profile ? mime_now_ns() : 0;
            MvkMirrorEvent *event = nullptr;
            if (c->profile) {
                if (events && event_count < MIRROR_PROFILE_EVENTS) {
                    event = &events[event_count++];
                    *event = (MvkMirrorEvent){.semaphore = semaphore, .slot = slot, .value = value,
                        .observed_ns = get_end, .get_ns = get_end - get_begin, .result = got};
                    if (got == VK_SUCCESS && slot >= 0)
                        event->observed = mirror_profile_capture(c, (uint32_t)slot, semaphore, value, get_end, get_begin, false);
                } else {
                    omitted++;
                }
            }
            if (c->watches[i].slot >= 0 && got == VK_SUCCESS) {
                if (value >= c->watches[i].value) {
                    uint64_t publish_begin = c->profile ? mime_now_ns() : 0;
                    uint64_t published_ns = mirror_publish(c, (uint32_t)c->watches[i].slot, value, &reached);
                    if (__atomic_load_n(&c->header->wait_events, __ATOMIC_SEQ_CST))
                        reached = true;
                    if (event) {
                        event->published_ns = published_ns;
                        event->publish_ns = (c->profile ? mime_now_ns() : 0) - publish_begin;
                        if (published_ns)
                            event->published = mirror_profile_capture(c, (uint32_t)slot, semaphore, value, published_ns, get_begin, true);
                    }
                    if (c->watches[i].target && value >= c->watches[i].target) {
                        c->watches[i] = c->watches[--c->watch_count];
                        continue;
                    }
                    c->watches[i].value = value + 1;
                }
                i++;
                continue;
            }
            if (got != VK_SUCCESS || value >= c->watches[i].value) {
                if (got == VK_SUCCESS && c->watches[i].notify_slot >= 0) {
                    uint64_t publish_begin = c->profile ? mime_now_ns() : 0;
                    uint64_t published_ns = mirror_publish(c, (uint32_t)c->watches[i].notify_slot, value, &reached);
                    if (event) {
                        event->published_ns = published_ns;
                        event->publish_ns = (c->profile ? mime_now_ns() : 0) - publish_begin;
                        if (published_ns)
                            event->published = mirror_profile_capture(c, (uint32_t)slot, semaphore, value, published_ns, get_begin, true);
                    }
                }
                c->watches[i] = c->watches[--c->watch_count];
                reached = true;
            } else {
                i++;
            }
        }
        c->rounds++;
        pthread_cond_broadcast(&c->watch_round);
        pthread_mutex_unlock(&c->watch_lock);
        uint64_t irq_begin = 0, irq_end = 0;
        if (reached) {
            irq_begin = c->profile ? mime_now_ns() : 0;
            notify_semaphore_events(c);
            irq_end = c->profile ? mime_now_ns() : 0;
        }
        if (c->profile) {
            if (need_wait) {
                MhpAdd(c->profile, "watch_driver_wait", wait_end - wait_begin);
                if (waited != VK_SUCCESS)
                    MhpCount(c->profile, "watch_driver_wait_errors", 1);
            }
            MhpAdd(c->profile, "watch_lock_reacquire", lock_end - lock_begin);
            MhpCount(c->profile, "watch_rounds", 1);
            MhpCount(c->profile, "watch_event_stats_omitted", omitted);
            if (reached)
                MhpAdd(c->profile, "watch_irq", irq_end - irq_begin);
            for (uint32_t i = 0; i < event_count; i++) {
                const MvkMirrorEvent *event = &events[i];
                MhpAdd(c->profile, "watch_get_counter", event->get_ns);
                if (event->result != VK_SUCCESS)
                    MhpCount(c->profile, "watch_get_counter_errors", 1);
                if (event->result == VK_SUCCESS && event->slot >= 0)
                    mirror_profile_observed(c, &event->observed, (uint32_t)event->slot, event->semaphore,
                                             event->value, event->observed_ns);
                if (event->publish_ns)
                    MhpAdd(c->profile, "watch_mirror_publish", event->publish_ns);
                if (event->published_ns)
                    mirror_profile_published(c, &event->published, (uint32_t)event->slot, event->semaphore, event->value,
                                              event->published_ns, wait_begin, wait_end, lock_begin, lock_end,
                                              event->observed_ns, event->get_ns, irq_end);
            }
        }
    }
    free(semaphores);
    free(values);
    free(events);
    return nullptr;
}

static bool start_watcher(MvkConnection *c)
{
    if (c->watching)
        return true;
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    if (c->fn.vkCreateSemaphore(c->device, &info, nullptr, &c->wake) != VK_SUCCESS)
        return false;
    c->wake_value = 0;
    c->watch_waiting = false;
    c->watch_stop = false;
    if (pthread_create(&c->watcher, nullptr, watcher_main, c) != 0) {
        c->fn.vkDestroySemaphore(c->device, c->wake, nullptr);
        c->wake = VK_NULL_HANDLE;
        return false;
    }
    c->watching = true;
    return true;
}

static bool add_watch(MvkConnection *c, VkSemaphore semaphore, uint64_t value, int32_t slot, int32_t notify_slot,
                      uint64_t target)
{
    if (c->watch_count == c->watch_capacity) {
        uint64_t capacity = c->watch_capacity ? (uint64_t)c->watch_capacity * 2 : 16;
        if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(*c->watches))
            return false;
        MvkWatch *watches = realloc(c->watches, (size_t)capacity * sizeof(*c->watches));
        if (!watches)
            return false;
        c->watches = watches;
        c->watch_capacity = (uint32_t)capacity;
    }
    c->watches[c->watch_count++] = (MvkWatch){semaphore, value, slot, notify_slot, target};
    return true;
}

static int32_t mirror_slot_of(const MvkConnection *c, VkSemaphore sem)
{
    if (!c->mirror_count || !sem)
        return -1;
    for (uint32_t i = 0; i < c->mirror_hi; i++)
        if (c->mirrors[i].semaphore == sem)
            return (int32_t)i;
    return -1;
}

/* polls mirrored semaphores directly on the connection thread during its short idle spin. */
static void poll_mirrors(MvkConnection *c)
{
    if (!c->mirrors_pending || !c->device || !c->fn.vkGetSemaphoreCounterValue)
        return;
    bool pending = false;
    bool wake = false;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        VkSemaphore sem = c->mirrors[i].semaphore;
        if (!sem)
            continue;
        uint64_t target = c->mirrors[i].target;
        if (__atomic_load_n(&c->header->mirror[i], __ATOMIC_RELAXED) >= target)
            continue;
        uint64_t value = 0;
        uint64_t get_begin = c->profile ? mime_now_ns() : 0;
        VkResult got = c->fn.vkGetSemaphoreCounterValue(c->device, sem, &value);
        uint64_t get_end = c->profile ? mime_now_ns() : 0;
        if (got == VK_SUCCESS) {
            uint64_t publish_begin = c->profile ? mime_now_ns() : 0;
            uint64_t prior = __atomic_load_n(&c->header->mirror[i], __ATOMIC_RELAXED);
            uint64_t published_ns = mirror_publish(c, i, value, &wake);
            if ((published_ns || value > prior) && __atomic_load_n(&c->header->wait_events, __ATOMIC_SEQ_CST))
                wake = true;
            uint64_t publish_end = c->profile ? mime_now_ns() : 0;
            if (c->profile) {
                MvkMirrorSample observed = mirror_profile_capture(c, i, sem, value, get_end, get_begin, false);
                mirror_profile_observed(c, &observed, i, sem, value, get_end);
                MhpAdd(c->profile, "poll_mirror_publish", publish_end - publish_begin);
                if (published_ns) {
                    MvkMirrorSample published = mirror_profile_capture(c, i, sem, value, published_ns, get_begin, true);
                    mirror_profile_published(c, &published, i, sem, value, published_ns,
                                              0, 0, 0, 0, get_end, get_end - get_begin, 0);
                }
            }
            if (value < target)
                pending = true;
        }
        MhpAdd(c->profile, "poll_get_counter", get_end - get_begin);
        if (got != VK_SUCCESS) {
            pending = true;
            MhpCount(c->profile, "poll_get_counter_errors", 1);
        }
    }
    c->mirrors_pending = pending;
    if (wake)
        notify_semaphore_events(c);
}

/* arms the background watcher for lazy fence mirrors whose GPU work outlived the short idle spin. */
static void arm_lazy_mirrors(MvkConnection *c)
{
    if (!c->mirrors_pending || !c->device || !c->fn.vkWaitSemaphores)
        return;
    bool locked = false;
    bool changed = false;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        VkSemaphore sem = c->mirrors[i].semaphore;
        if (!sem || !c->mirrors[i].lazy)
            continue;
        uint64_t target = c->mirrors[i].target;
        uint64_t cur = __atomic_load_n(&c->header->mirror[i], __ATOMIC_ACQUIRE);
        if (cur >= target)
            continue;
        if (!locked) {
            if (!start_watcher(c))
                break;
            pthread_mutex_lock(&c->watch_lock);
            locked = true;
        }
        bool found = false;
        for (uint32_t k = 0; k < c->watch_count && !found; k++) {
            if (c->watches[k].slot == (int32_t)i && c->watches[k].semaphore == sem) {
                if (cur + 1 < c->watches[k].value) {
                    c->watches[k].value = cur + 1;
                    changed = true;
                }
                if (target > c->watches[k].target)
                    c->watches[k].target = target;
                found = true;
            }
        }
        if (!found) {
            if (add_watch(c, sem, cur + 1, (int32_t)i, -1, target))
                changed = true;
            else
                c->mirrors_pending = true;
        }
    }
    if (locked) {
        if (changed)
            wake_watcher(c);
        pthread_mutex_unlock(&c->watch_lock);
    }
}

/*
 * mirror timeline values in a header slot so the guest can read them without calls. update on advancement;
 * the guest reuses a slot only after the connection processes semaphore destruction.
 */
static VkResult mirror_semaphore(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(d, 0);
    uint32_t raw_slot = mvk_get_u32(d);
    bool lazy = (raw_slot & MVK_MIRROR_LAZY) != 0;
    uint32_t slot = raw_slot & ~MVK_MIRROR_LAZY;
    if (d->error || !c->device || !semaphore || slot >= MVK_MIRRORS ||
        !c->fn.vkWaitSemaphores || !c->fn.vkGetSemaphoreCounterValue)
        return VK_ERROR_INITIALIZATION_FAILED;
    uint64_t value = 0;
    VkResult result = c->fn.vkGetSemaphoreCounterValue(c->device, semaphore, &value);
    if (result != VK_SUCCESS)
        return result;
    if (!lazy) {
        if (!start_watcher(c))
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        pthread_mutex_lock(&c->watch_lock);
        if (!add_watch(c, semaphore, value + 1, (int32_t)slot, -1, 0)) {
            pthread_mutex_unlock(&c->watch_lock);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    __atomic_store_n(&c->header->mirror[slot], value, __ATOMIC_RELEASE);
    if (!c->mirrors[slot].semaphore)
        c->mirror_count++;
    if (slot + 1 > c->mirror_hi)
        c->mirror_hi = slot + 1;
    mirror_profile_reset(c, slot);
    c->mirrors[slot].semaphore = semaphore;
    c->mirrors[slot].target = value;
    c->mirrors[slot].lazy = lazy;
    if (!lazy) {
        wake_watcher(c);
        pthread_mutex_unlock(&c->watch_lock);
    }
    return VK_SUCCESS;
}

/* importing another device semaphore payload invalidates the cached value; refresh both mirror and watch. */
void mvk_mirror_refresh(MvkConnection *c, VkSemaphore semaphore)
{
    uint64_t value = 0;
    int32_t slot = mirror_slot_of(c, semaphore);
    if (slot < 0 || !c->device || !c->fn.vkGetSemaphoreCounterValue)
        return;
    if (c->watching)
        pthread_mutex_lock(&c->watch_lock);
    bool refreshed = c->fn.vkGetSemaphoreCounterValue(c->device, semaphore, &value) == VK_SUCCESS;
    if (refreshed) {
        __atomic_store_n(&c->header->mirror[slot], value, __ATOMIC_RELEASE);
        for (uint32_t i = 0; i < c->watch_count; i++)
            if (c->watches[i].semaphore == semaphore && c->watches[i].slot == slot)
                c->watches[i].value = value + 1;
    }
    if (c->watching) {
        wake_watcher(c);
        pthread_mutex_unlock(&c->watch_lock);
    }
    if (refreshed && __atomic_load_n(&c->header->wait_events, __ATOMIC_SEQ_CST))
        notify_semaphore_events(c);
}

/* used by video and external semaphore paths to arm a mirrored signal value. */
void mvk_mirror_arm(MvkConnection *c, VkSemaphore semaphore, uint64_t value)
{
    note_mirror_signal(c, semaphore, value, 0, c->profile ? mime_now_ns() : 0);
}

static void watch_semaphores(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint32_t n = mvk_get_u32(d);
    if (d->error || !c->device || !c->fn.vkWaitSemaphores)
        return;
    bool changed = false;
    bool ready = false;
    pthread_mutex_lock(&c->watch_lock);
    for (uint32_t i = 0; i < n && !d->error; i++) {
        VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(d, 0);
        uint64_t value = mvk_get_u64(d);
        if (d->error)
            break;
        bool known = !semaphore;
        for (uint32_t k = 0; k < c->watch_count && !known; k++)
            known = c->watches[k].slot < 0 && c->watches[k].semaphore == semaphore && c->watches[k].value == value;
        if (known)
            continue;
        int32_t slot = mirror_slot_of(c, semaphore);
        if (slot >= 0) {
            /* The work can finish while the watch travels through the command ring. */
            uint64_t completed = __atomic_load_n(&c->header->mirror[slot], __ATOMIC_ACQUIRE);
            if (completed >= value) {
                ready = true;
                continue;
            }
            if (c->fn.vkGetSemaphoreCounterValue(c->device, semaphore, &completed) == VK_SUCCESS && completed >= value) {
                mirror_publish(c, (uint32_t)slot, completed, &ready);
                ready = true;
                continue;
            }
        }
        if (!start_watcher(c))
            break;
        if (!add_watch(c, semaphore, value, -1, slot, 0))
            break;
        changed = true;
    }
    if (changed)
        wake_watcher(c);
    pthread_mutex_unlock(&c->watch_lock);
    if (ready)
        notify_semaphore_events(c);
}

/* a semaphore going away leaves the watches, and the watcher's wait, before it is destroyed. */
void mvk_unwatch(MvkConnection *c, VkSemaphore semaphore)
{
    if (!c->watching)
        return;
    pthread_mutex_lock(&c->watch_lock);
    bool watched = false;
    for (uint32_t i = 0; i < c->watch_count;) {
        if (c->watches[i].semaphore == semaphore) {
            c->watches[i] = c->watches[--c->watch_count];
            watched = true;
        } else {
            i++;
        }
    }
    /* With no active snapshot, removing the watch under the lock is enough. */
    if (watched && c->watch_waiting) {
        uint64_t round = c->rounds;
        wake_watcher(c);
        while (c->watch_waiting && c->rounds == round)
            pthread_cond_wait(&c->watch_round, &c->watch_lock);
    }
    pthread_mutex_unlock(&c->watch_lock);
}

static void stop_watcher(MvkConnection *c)
{
    if (!c->watching)
        return;
    pthread_mutex_lock(&c->watch_lock);
    c->watch_stop = true;
    wake_watcher(c);
    pthread_mutex_unlock(&c->watch_lock);
    pthread_join(c->watcher, nullptr);
    c->fn.vkDestroySemaphore(c->device, c->wake, nullptr);
    c->wake = VK_NULL_HANDLE;
    c->watch_count = 0;
    c->watch_waiting = false;
    c->watching = false;
}

/* ------------------------------------------------------------------ running calls. */

static void destroy_instance(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    uint64_t instance = (uint64_t)(uintptr_t)call->conn->instance;
    if (!d->error && instance && table_get(call->conn, id) == instance)
        table_set(call->conn, id, 0);
}

static void run_hand(MvkCall *call)
{
    switch (call->header.op) {
    case MVK_OP_INSTANCE_EXTENSIONS: instance_extensions(call); break;
    case MVK_OP_CREATE_INSTANCE: create_instance(call); break;
    case MVK_OP_DESTROY_INSTANCE: destroy_instance(call); break;
    case MVK_OP_PHYSICAL_DEVICES: physical_devices(call); break;
    case MVK_OP_DEVICE_EXTENSIONS: device_extensions(call); break;
    case MVK_OP_CREATE_DEVICE: create_device(call); break;
    case MVK_OP_DESTROY_DEVICE: destroy_device(call); break;
    case MVK_OP_ALLOCATE_MEMORY: allocate_memory(call); break;
    case MVK_OP_FREE_MEMORY: free_memory(call); break;
    case MVK_OP_ALLOCATE_COMMAND_BUFFERS: allocate_command_buffers(call); break;
    case MVK_OP_FREE_COMMAND_BUFFERS: free_command_buffers(call); break;
    case MVK_OP_RECORD: record(call); break;
    case MVK_OP_RESET_COMMAND_BUFFER: reset_command_buffer(call); break;
    case MVK_OP_RESET_COMMAND_POOL: reset_command_pool(call); break;
    case MVK_OP_DESTROY_COMMAND_POOL: destroy_command_pool(call); break;
    case MVK_OP_QUEUE_SUBMIT: queue_submit(call); break;
    case MVK_OP_QUEUE_SUBMIT2:
    case MVK_OP_D12_SUBMIT2: queue_submit2(call); break;
    case MVK_OP_QUEUE_WAIT_IDLE: queue_wait_idle(call); break;
    case MVK_OP_QUEUE_BIND_SPARSE: queue_bind_sparse(call); break;
    case MVK_OP_DEVICE_WAIT_IDLE: device_wait_idle(call); break;
    case MVK_OP_CREATE_FENCE:
    case MVK_OP_CREATE_SEMAPHORE:
    case MVK_OP_CREATE_EVENT:
    case MVK_OP_CREATE_DESCRIPTOR_POOL: create_object(call, (int)call->header.op); break;
    case MVK_OP_DESTROY_FENCE:
    case MVK_OP_DESTROY_SEMAPHORE:
    case MVK_OP_DESTROY_EVENT:
    case MVK_OP_DESTROY_DESCRIPTOR_POOL: destroy_object(call, (int)call->header.op); break;
    case MVK_OP_WAIT_FENCES: wait_fences(call); break;
    case MVK_OP_FENCE_STATUS: fence_status(call); break;
    case MVK_OP_RESET_FENCES: reset_fences(call); break;
    case MVK_OP_WAIT_SEMAPHORES: wait_semaphores(call); break;
    case MVK_OP_SEMAPHORE_VALUE: semaphore_value(call); break;
    case MVK_OP_SIGNAL_SEMAPHORE: signal_semaphore(call); break;
    case MVK_OP_EVENT_STATUS:
    case MVK_OP_SET_EVENT:
    case MVK_OP_RESET_EVENT: event_op(call, (int)call->header.op); break;
    case MVK_OP_ALLOCATE_DESCRIPTOR_SETS: allocate_descriptor_sets(call); break;
    case MVK_OP_FREE_DESCRIPTOR_SETS: free_descriptor_sets(call); break;
    case MVK_OP_RESET_DESCRIPTOR_POOL: reset_descriptor_pool(call); break;
    case MVK_OP_QUERY_POOL_RESULTS: query_pool_results(call); break;
    case MVK_OP_CREATE_SWAPCHAIN: mvk_wsi_create_swapchain(call); break;
    case MVK_OP_DESTROY_SWAPCHAIN: mvk_wsi_destroy_swapchain(call); break;
    case MVK_OP_ACQUIRE_IMAGE: mvk_wsi_acquire(call); break;
    case MVK_OP_PRESENT: mvk_wsi_present(call, MVK_D12_NO_SLOT); break;
    case MVK_OP_D12_PRESENT: d12_present(call); break;
    case MVK_OP_HDR_METADATA: mvk_wsi_hdr_metadata(call); break;
    case MVK_OP_GET_DESCRIPTOR: get_descriptor(call); break;
    case MVK_OP_WRITE_DESCRIPTORS: write_descriptors(call); break;
    case MVK_OP_WATCH_SEMAPHORES: watch_semaphores(call); break;
    case MVK_OP_MIRROR_SEMAPHORE: {
        VkResult result = mirror_semaphore(call);
        if (call->header.reply != MVK_NO_REPLY)
            reply_result(call, result);
        break;
    }
    case MVK_OP_VIDEO_CAPS: mvk_video_caps(call); break;
    case MVK_OP_VIDEO_CREATE: mvk_video_create(call); break;
    case MVK_OP_VIDEO_DESTROY: mvk_video_destroy(call); break;
    case MVK_OP_VIDEO_DECODE: mvk_video_decode(call); break;
    case MVK_OP_SHARE_EXPORT_MEMORY: mvk_share_export_memory(call); break;
    case MVK_OP_SHARE_IMPORT_MEMORY: mvk_share_import_memory(call); break;
    case MVK_OP_SHARE_EXPORT_SEMAPHORE: mvk_share_export_semaphore(call); break;
    case MVK_OP_SHARE_IMPORT_SEMAPHORE: mvk_share_import_semaphore(call); break;
    default:
        mime_warn("vulkan: unknown call %#x", call->header.op);
        break;
    }
}

static struct {
    uint64_t calls, ns, replies;
} g_op_stats[MVK_OP_GENERATED_COUNT + 256];

static void run_call(MvkCall *call)
{
    uint32_t op = call->header.op;
    MvkConnection *c = call->conn;
    static int op_stats = -1;
    if (op_stats < 0)
        op_stats = getenv("MIME_VK_STATS") != nullptr || getenv("MIME_DEBUG") != nullptr;
    bool track_stats = op_stats || c->profile != nullptr;
    uint64_t began = track_stats ? mime_now_ns() : 0;
    mvk_video_enter(c);
    if (c->jobs) {
        uint32_t finished = __atomic_load_n(&c->jobs_finished, __ATOMIC_ACQUIRE);
        if (finished != c->jobs_seen) {
            c->jobs_seen = finished;
            reap_jobs(c);
        }
        if (c->jobs && waits_for_jobs(c, op))
            drain_jobs(c);
    }
    if (c->records && records_waited_for(call, op))
        drain_records(c);
    uint64_t destroy_pid = 0;
    if (op == MVK_OP_vkDestroyPipelineLayout && c->d12pipe) {
        MvkDecoder peek = call->in;
        mvk_get_handle(&peek, 1);
        VkPipelineLayout layout = (VkPipelineLayout)mvk_get_handle(&peek, 0);
        if (!peek.error && layout)
            mvk_d12pipe_forget_layout(c, layout);
    } else if (op == MVK_OP_vkDestroyPipelineCache && c->d12pipe) {
        MvkDecoder peek = call->in;
        mvk_get_handle(&peek, 1);
        VkPipelineCache cache = (VkPipelineCache)mvk_get_handle(&peek, 0);
        if (!peek.error && cache)
            mvk_d12pipe_forget_cache(c, cache);
    } else if (op == MVK_OP_vkDestroyPipeline) {
        MvkDecoder peek = call->in;
        mvk_get_handle(&peek, 1);
        uint64_t pid = mvk_get_u64(&peek);
        if (!peek.error && pid) {
            if (c->jobs)
                await_id(c, pid);
            if (c->d12pipe)
                mvk_d12pipe_forget_pipeline(c, pid);
            destroy_pid = pid;
        }
    }
    /* MIME_VK_SYNC_SHADERS=1 serializes shader creation in call order for comparison with worker execution. */
    static int sync_shaders = -1;
    if (sync_shaders < 0)
        sync_shaders = getenv("MIME_VK_SYNC_SHADERS") != nullptr;
    if (op == MVK_OP_vkCreateGraphicsPipelines || op == MVK_OP_vkCreateComputePipelines ||
        (op == MVK_OP_vkCreateShadersEXT && !sync_shaders))
        create_pipelines_aside(call);
    else if (c->shader_cache && op == MVK_OP_vkCreateDescriptorSetLayout)
        shader_layout_create(call);
    else if (c->shader_cache && op == MVK_OP_vkDestroyDescriptorSetLayout)
        shader_layout_destroy(call);
    else if (call->header.reply != MVK_NO_REPLY &&
             (op == MVK_OP_vkCreateCommandPool || op == MVK_OP_vkCreateDescriptorSetLayout ||
              op == MVK_OP_vkDestroyDescriptorSetLayout))
        checked_pool_or_layout(call);
    else if (op == MVK_OP_D12_CREATE_GRAPHICS_PIPELINE || op == MVK_OP_D12_CREATE_COMPUTE_PIPELINE)
        create_d12_pipeline_aside(call);
    else if (op == MVK_OP_vkDestroyPipeline && destroy_pid && !lookup(c, destroy_pid))
        ;
    else if (op > MVK_OP_NONE && op < MVK_OP_GENERATED_COUNT && mvk_generated_commands[op])
        mvk_generated_commands[op](call);
    else if (op >= MVK_OP_HAND && op < MVK_OP_HAND_END)
        run_hand(call);
    else
        mime_warn("vulkan: unknown call %#x", op);
    if (destroy_pid)
        bind(c, destroy_pid, 0);
    if (call->in.error)
        mime_warn("vulkan: malformed call %#x", op);
    if (track_stats) {
        uint64_t took = mime_now_ns() - began;
        /* per-call host time for the machine dump; replies also cost a guest round trip. */
        uint32_t slot = op >= MVK_OP_HAND ? MVK_OP_GENERATED_COUNT + (op - MVK_OP_HAND) : op;
        if (slot < sizeof(g_op_stats) / sizeof(g_op_stats[0])) {
            __atomic_fetch_add(&g_op_stats[slot].calls, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_op_stats[slot].ns, took, __ATOMIC_RELAXED);
            if (call->header.reply != MVK_NO_REPLY)
                __atomic_fetch_add(&g_op_stats[slot].replies, 1, __ATOMIC_RELAXED);
        }
        /* slow driver calls for MIME_DEBUG. */
        if (took > 2000000)
            mime_debug("vulkan: connection %u call %#x took %llu us", c->index, op, (unsigned long long)(took / 1000));
    }
}

/* dumps call counts and durations, then resets them. */
void mime_vk_dump_stats(void)
{
    static const char *const job_names[3] = {"shader objects", "graphics pipelines", "compute pipelines"};
    for (int i = 0; i < 3; i++) {
        if (g_job_stats[i].creations)
            mime_info("vulkan: %llu %s made aside, %llu ms in the driver", (unsigned long long)g_job_stats[i].creations,
                      job_names[i], (unsigned long long)(g_job_stats[i].ns / 1000000));
        g_job_stats[i].creations = g_job_stats[i].ns = 0;
    }
    uint64_t total_calls = 0, total_ns = 0, total_replies = 0;
    for (size_t i = 0; i < sizeof(g_op_stats) / sizeof(g_op_stats[0]); i++) {
        total_calls += g_op_stats[i].calls;
        total_ns += g_op_stats[i].ns;
        total_replies += g_op_stats[i].replies;
    }
    if (!total_calls)
        return;
    mime_info("vulkan: %llu calls, %llu of them waited for by the guest, %llu ms in the host", (unsigned long long)total_calls,
              (unsigned long long)total_replies, (unsigned long long)(total_ns / 1000000));
    for (int round = 0; round < 40; round++) {
        size_t best = 0;
        uint64_t most = 0;
        for (size_t i = 0; i < sizeof(g_op_stats) / sizeof(g_op_stats[0]); i++)
            if (g_op_stats[i].ns > most)
                most = g_op_stats[i].ns, best = i;
        if (!most)
            break;
        const char *name = best < MVK_OP_GENERATED_COUNT ? mvk_generated_names[best] : "hand-written";
        mime_info("vulkan: %s (%zu): %llu calls, %llu with a reply, %llu ms", name ? name : "?", best,
                  (unsigned long long)g_op_stats[best].calls, (unsigned long long)g_op_stats[best].replies,
                  (unsigned long long)(g_op_stats[best].ns / 1000000));
        g_op_stats[best].ns = 0;
    }
    memset(g_op_stats, 0, sizeof(g_op_stats));
}

static bool is_gfx_draw_op(uint32_t op)
{
    switch (op) {
    case MVK_OP_vkCmdDraw:
    case MVK_OP_vkCmdDrawIndexed:
    case MVK_OP_vkCmdDrawIndirect:
    case MVK_OP_vkCmdDrawIndexedIndirect:
    case MVK_OP_vkCmdDrawIndirectCount:
    case MVK_OP_vkCmdDrawIndexedIndirectCount:
    case MVK_OP_vkCmdDrawIndirectByteCountEXT:
    case MVK_OP_vkCmdDrawMeshTasksNV:
    case MVK_OP_vkCmdDrawMeshTasksIndirectNV:
    case MVK_OP_vkCmdDrawMeshTasksIndirectCountNV:
    case MVK_OP_vkCmdDrawIndirect2KHR:
    case MVK_OP_vkCmdDrawIndexedIndirect2KHR:
    case MVK_OP_vkCmdDrawIndirectCount2KHR:
    case MVK_OP_vkCmdDrawIndexedIndirectCount2KHR:
    case MVK_OP_vkCmdDrawIndirectByteCount2EXT:
    case MVK_OP_vkCmdDrawMeshTasksIndirect2EXT:
    case MVK_OP_vkCmdDrawMeshTasksIndirectCount2EXT:
    case MVK_OP_vkCmdDrawMeshTasksEXT:
    case MVK_OP_vkCmdDrawMeshTasksIndirectEXT:
    case MVK_OP_vkCmdDrawMeshTasksIndirectCountEXT:
    case MVK_OP_vkCmdDrawMultiEXT:
    case MVK_OP_vkCmdDrawMultiIndexedEXT:
    case MVK_OP_vkCmdDrawClusterHUAWEI:
    case MVK_OP_vkCmdDrawClusterIndirectHUAWEI:
        return true;
    default:
        return false;
    }
}

static bool is_comp_dispatch_op(uint32_t op)
{
    switch (op) {
    case MVK_OP_vkCmdDispatch:
    case MVK_OP_vkCmdDispatchIndirect:
    case MVK_OP_vkCmdDispatchBase:
    case MVK_OP_vkCmdDispatchIndirect2KHR:
        return true;
    default:
        return false;
    }
}

/* Recorded commands use the same fixed-width fields on both guest ABIs. Byte
 * arrays (notably vertex offsets) need only be four-byte aligned. */
static inline uint32_t replay_u32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t replay_u64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

/* Check the full wire length before any narrowing, layout lookup or blob read.
 * The all-ones null sentinel cannot equal a 32-bit push size. */
static inline bool replay_valid_push(const uint8_t *in, size_t bytes)
{
    if (bytes < 32)
        return false;
    uint64_t len = replay_u64(in + 24);
    return len == replay_u32(in + 16) && len <= bytes - 32;
}

typedef struct ReplaySets {
    uint32_t count, has_sets;
    uint32_t dynamic, has_offsets;
    const uint8_t *offsets;
} ReplaySets;

/* Preflight both arrays before resolving IDs or entering the generated decoder.
 * The first ID adds four bytes of alignment only if there is an ID. */
static inline bool replay_decode_sets(const uint8_t *in, size_t bytes, ReplaySets *b)
{
    if (bytes < 28)
        return false;
    b->count = replay_u32(in + 20);
    b->has_sets = replay_u32(in + 24);
    size_t at = 28;
    if (b->count) {
        if (!b->has_sets || bytes < 32 || b->count > (bytes - 32) / 8)
            return false;
        at = 32 + (size_t)b->count * 8;
    }
    if (bytes - at < 8)
        return false;
    b->dynamic = replay_u32(in + at);
    b->has_offsets = replay_u32(in + at + 4);
    b->offsets = in + at + 8;
    return (!b->dynamic || b->has_offsets) && b->dynamic <= (bytes - at - 8) / 4;
}

/* mvk_alloc rounds each present array separately, even an empty one. */
static inline uint64_t replay_array_bytes(uint32_t count, size_t width)
{
    return count ? ((uint64_t)count * width + 15) & ~15ull : 16;
}

/* 0 keeps the five direct commands, 1 walks offsets, and 2 walks pointers
 * and specializes the single-set bind. All modes validate recorded inputs. */
#ifndef MVK_REPLAY_MODE
#define MVK_REPLAY_MODE 2
#endif
static_assert(MVK_REPLAY_MODE >= 0 && MVK_REPLAY_MODE <= 2);

/* A speculative miss must not join an async job, wait for it or publish a
 * binding. Only the ordinary decoder may do a full lookup. */
static inline uint64_t replay_handle(const uint64_t *c0, uint64_t id)
{
    if (!c0 || !id || id >= CHUNK_IDS)
        return 0;
    return __atomic_load_n(&c0[id], __ATOMIC_ACQUIRE);
}

static inline bool replay_vertex_binding(const MvkDispatch *fn, VkCommandBuffer buffer, const uint64_t *c0,
                                         const uint8_t *in, bool extended)
{
    if (replay_u32(in + 4) != 1 || replay_u32(in + 8) != 1 || replay_u32(in + 24) != 1)
        return false;
    VkBuffer vb = (VkBuffer)replay_handle(c0, replay_u64(in + 16));
    if (!vb)
        return false;
    VkDeviceSize offset = replay_u64(in + 28);
    if (extended) {
        if (!fn->vkCmdBindVertexBuffers2 || replay_u32(in + 36) != 1 || replay_u32(in + 48) != 1)
            return false;
        VkDeviceSize size = replay_u64(in + 40), stride = replay_u64(in + 52);
        fn->vkCmdBindVertexBuffers2(buffer, replay_u32(in), 1, &vb, &offset, &size, &stride);
    } else {
        if (!fn->vkCmdBindVertexBuffers)
            return false;
        fn->vkCmdBindVertexBuffers(buffer, replay_u32(in), 1, &vb, &offset);
    }
    return true;
}

#if MVK_REPLAY_MODE
static MVK_NOINLINE bool replay_bind_sets(const MvkDispatch *fn, VkCommandBuffer buffer, const uint64_t *c0,
                                         const uint8_t *in, VkPipelineLayout layout, const ReplaySets *b)
{
    VkDescriptorSet sets[4];
    uint32_t offsets[4];
    for (uint32_t i = 0; i < b->count; i++) {
        sets[i] = (VkDescriptorSet)replay_handle(c0, replay_u64(in + 32 + i * 8));
        if (!sets[i])
            return false;
    }
    if (b->dynamic)
        memcpy(offsets, b->offsets, b->dynamic * sizeof(*offsets));
    fn->vkCmdBindDescriptorSets(buffer, (VkPipelineBindPoint)replay_u32(in), layout, replay_u32(in + 16),
                                b->count, sets, b->dynamic, b->has_offsets ? offsets : nullptr);
    return true;
}

static MVK_NOINLINE bool replay_push_descriptor(const MvkDispatch *fn, VkCommandBuffer buffer, const uint64_t *c0,
                                               const uint8_t *in)
{
    /* One write with no chain, null dstSet and only a buffer info. */
    if (!fn->vkCmdPushDescriptorSet || replay_u32(in + 20) != 1 || replay_u32(in + 24) != 1 ||
        replay_u32(in + 28) || replay_u64(in + 32) || replay_u32(in + 48) != 1 || replay_u32(in + 56) ||
        replay_u32(in + 60) != 1 || replay_u32(in + 88))
        return false;
    VkDescriptorType type = (VkDescriptorType)replay_u32(in + 52);
    if (type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
        return false;
    VkPipelineLayout layout = (VkPipelineLayout)replay_handle(c0, replay_u64(in + 8));
    VkBuffer vb = (VkBuffer)replay_handle(c0, replay_u64(in + 64));
    if (!layout || !vb)
        return false;
    VkDescriptorBufferInfo info = {vb, replay_u64(in + 72), replay_u64(in + 80)};
    VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstBinding = replay_u32(in + 40),
        .dstArrayElement = replay_u32(in + 44),
        .descriptorCount = 1,
        .descriptorType = type,
        .pBufferInfo = &info,
    };
    fn->vkCmdPushDescriptorSet(buffer, (VkPipelineBindPoint)replay_u32(in), layout, replay_u32(in + 16), 1, &write);
    return true;
}

static MVK_NOINLINE bool replay_viewport(const MvkDispatch *fn, VkCommandBuffer buffer, const uint8_t *in)
{
    if (!fn->vkCmdSetViewport || replay_u32(in + 4) != 1 || replay_u32(in + 8) != 1)
        return false;
    VkViewport viewport = {
        mvk_bits_f32(replay_u32(in + 12)), mvk_bits_f32(replay_u32(in + 16)),
        mvk_bits_f32(replay_u32(in + 20)), mvk_bits_f32(replay_u32(in + 24)),
        mvk_bits_f32(replay_u32(in + 28)), mvk_bits_f32(replay_u32(in + 32)),
    };
    fn->vkCmdSetViewport(buffer, replay_u32(in), 1, &viewport);
    return true;
}

static MVK_NOINLINE bool replay_scissor(const MvkDispatch *fn, VkCommandBuffer buffer, const uint8_t *in)
{
    if (!fn->vkCmdSetScissor || replay_u32(in + 4) != 1 || replay_u32(in + 8) != 1)
        return false;
    VkRect2D rect = {
        .offset = {(int32_t)replay_u32(in + 12), (int32_t)replay_u32(in + 16)},
        .extent = {replay_u32(in + 20), replay_u32(in + 24)},
    };
    fn->vkCmdSetScissor(buffer, replay_u32(in), 1, &rect);
    return true;
}
#endif

static inline bool replay_header(const uint8_t *p, size_t remaining, MvkStreamCommand *h)
{
    if (remaining < sizeof(*h))
        return false;
    memcpy(h, p, sizeof(*h));
    return h->size >= sizeof(*h) && !(h->size & 7) && h->size <= remaining;
}

/* The caller has checked the framing and both pipeline flags. A false return
 * leaves the entire record to the ordinary decoder, including all lookups. */
static inline bool replay_record(MvkConnection *c, VkCommandBuffer buffer, const uint64_t *c0,
                                 MvkStreamCommand h, const uint8_t *in)
{
    const MvkDispatch *fn = &c->fn;
    size_t bytes = h.size - sizeof(h);
    switch (h.op) {
    case MVK_OP_vkCmdDrawIndexed: {
        if (h.size != 32 || !fn->vkCmdDrawIndexed)
            return false;
        uint32_t w[5];
        memcpy(w, in, sizeof(w));
        fn->vkCmdDrawIndexed(buffer, w[0], w[1], w[2], (int32_t)w[3], w[4]);
        return true;
    }
    case MVK_OP_vkCmdDraw: {
        if (h.size != 24 || !fn->vkCmdDraw)
            return false;
        uint32_t w[4];
        memcpy(w, in, sizeof(w));
        fn->vkCmdDraw(buffer, w[0], w[1], w[2], w[3]);
        return true;
    }
    case MVK_OP_vkCmdDispatch: {
        if (h.size != 24 || !fn->vkCmdDispatch)
            return false;
        uint32_t w[3];
        memcpy(w, in, sizeof(w));
        fn->vkCmdDispatch(buffer, w[0], w[1], w[2]);
        return true;
    }
    case MVK_OP_vkCmdPushConstants: {
        if (!fn->vkCmdPushConstants || !replay_valid_push(in, bytes))
            return false;
        uint32_t size = replay_u32(in + 16);
        if (bytes - 32 - size >= 8)
            return false;
        VkPipelineLayout layout = (VkPipelineLayout)replay_handle(c0, replay_u64(in));
        if (!layout)
            return false;
        fn->vkCmdPushConstants(buffer, layout, replay_u32(in + 8), replay_u32(in + 12), size, in + 32);
        return true;
    }
    case MVK_OP_vkCmdBindVertexBuffers2:
        return h.size == 72 && replay_vertex_binding(fn, buffer, c0, in, true);
#if MVK_REPLAY_MODE
    case MVK_OP_vkCmdBindVertexBuffers:
        return h.size == 48 && replay_vertex_binding(fn, buffer, c0, in, false);
    case MVK_OP_vkCmdBindIndexBuffer: {
        if (h.size != 32 || !fn->vkCmdBindIndexBuffer)
            return false;
        VkBuffer ib = (VkBuffer)replay_handle(c0, replay_u64(in));
        if (!ib)
            return false;
        fn->vkCmdBindIndexBuffer(buffer, ib, replay_u64(in + 8), (VkIndexType)replay_u32(in + 16));
        return true;
    }
    case MVK_OP_vkCmdBindPipeline: {
        if (h.size != 24 || !fn->vkCmdBindPipeline)
            return false;
        VkPipelineBindPoint bp = (VkPipelineBindPoint)replay_u32(in);
        uint64_t pid = replay_u64(in + 8);
        VkPipeline pipeline = (VkPipeline)replay_handle(c0, pid);
        if (!pipeline)
            return false;
        fn->vkCmdBindPipeline(buffer, bp, pipeline);
        if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS && c->d12pipe)
            mvk_d12pipe_touch(c, pid);
        return true;
    }
    case MVK_OP_vkCmdBindDescriptorSets: {
        ReplaySets b;
        if (!fn->vkCmdBindDescriptorSets || !replay_decode_sets(in, bytes, &b) ||
            !b.count || b.count > 4 || b.dynamic > 4 || b.has_sets != 1 || b.has_offsets > 1)
            return false;
        if ((size_t)(in + bytes - b.offsets) - b.dynamic * 4 >= 8)
            return false;
        VkPipelineLayout layout = (VkPipelineLayout)replay_handle(c0, replay_u64(in + 8));
        if (!layout)
            return false;
#if MVK_REPLAY_MODE == 2
        if (b.count == 1 && !b.dynamic) {
            VkDescriptorSet set = (VkDescriptorSet)replay_handle(c0, replay_u64(in + 32));
            if (!set)
                return false;
            uint32_t unused = 0;
            fn->vkCmdBindDescriptorSets(buffer, (VkPipelineBindPoint)replay_u32(in), layout, replay_u32(in + 16),
                                        1, &set, 0, b.has_offsets ? &unused : nullptr);
            return true;
        }
#endif
        return replay_bind_sets(fn, buffer, c0, in, layout, &b);
    }
    case MVK_OP_vkCmdPushDescriptorSet:
        return h.size == 104 && replay_push_descriptor(fn, buffer, c0, in);
    case MVK_OP_vkCmdSetViewport:
        return h.size == 48 && replay_viewport(fn, buffer, in);
    case MVK_OP_vkCmdSetScissor:
        return h.size == 40 && replay_scissor(fn, buffer, in);
#endif
    default:
        return false;
    }
}

#if MVK_REPLAY_MODE
/* Stop at the first untouched header, never crossing the current stream part. */
static MVK_NOINLINE size_t replay_common(MvkConnection *c, VkCommandBuffer buffer, const uint8_t *stream,
                                         size_t at, size_t size)
{
    const uint64_t *c0 = __atomic_load_n(&c->handle_chunk0, __ATOMIC_ACQUIRE);
    MvkStreamCommand h;
#if MVK_REPLAY_MODE == 1
    while (replay_header(stream + at, size - at, &h) &&
           replay_record(c, buffer, c0, h, stream + at + sizeof(h)))
        at += h.size;
    return at;
#else
    const uint8_t *p = stream + at, *end = stream + size;
    while (replay_header(p, (size_t)(end - p), &h) &&
           replay_record(c, buffer, c0, h, p + sizeof(h)))
        p += h.size;
    return (size_t)(p - stream);
#endif
}
#endif

static void run_stream_part(MvkCall *outer, VkCommandBuffer buffer, const uint8_t *stream, size_t size,
                            MvkStreamState *st)
{
    MvkConnection *c = outer->conn;
    const MvkDispatch *fn = &c->fn;
#if !MVK_REPLAY_MODE
    const uint64_t *c0 = __atomic_load_n(&c->handle_chunk0, __ATOMIC_ACQUIRE);
#endif
    bool in_rendering = st->in_rendering;
    bool bad_gfx = st->bad_gfx;
    bool bad_comp = st->bad_comp;
    MvkCall call = {
        .in = {nullptr, nullptr, nullptr, 0, c, outer->in.arena + outer->in.arena_used, 0,
               outer->in.arena_size - outer->in.arena_used},
        .conn = c,
        .fn = fn,
        .command_buffer = buffer,
        .header = {.reply = MVK_NO_REPLY},
    };
    size_t at = 0;
    while (size - at >= sizeof(MvkStreamCommand)) {
#if MVK_REPLAY_MODE
        if (!bad_gfx && !bad_comp)
            at = replay_common(c, buffer, stream, at, size);
#endif
        /* Recheck even after a run of hits. On a miss consume this record
         * here before trying the common loop again. */
        MvkStreamCommand h;
        if (!replay_header(stream + at, size - at, &h))
            break;
        const uint8_t *cmd_start = stream + at + sizeof(h);
        const uint8_t *cmd_end = stream + at + h.size;
        size_t payload = h.size - sizeof(h);
#if !MVK_REPLAY_MODE
        if (!bad_gfx && !bad_comp && replay_record(c, buffer, c0, h, cmd_start)) {
            at += h.size;
            continue;
        }
#endif

        call.header.op = h.op;
        call.header.size = h.size;
        call.in.start = cmd_start;
        call.in.p = cmd_start;
        call.in.end = cmd_end;
        call.in.error = 0;
        call.in.arena_used = 0;

        switch (h.op) {
        case MVK_OP_vkCmdBindPipeline: {
            uint32_t bp = mvk_get_u32(&call.in);
            uint64_t pid = mvk_get_u64(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                uint64_t handle = pid ? lookup(c, pid) : 0;
                if (__builtin_expect(pid && !handle, 0)) {
                    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS)
                        bad_gfx = true;
                    else if (bp == VK_PIPELINE_BIND_POINT_COMPUTE)
                        bad_comp = true;
                    at += h.size;
                    continue;
                }
                if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS)
                    bad_gfx = false;
                else if (bp == VK_PIPELINE_BIND_POINT_COMPUTE)
                    bad_comp = false;
                if (__builtin_expect(fn->vkCmdBindPipeline != nullptr, 1))
                    fn->vkCmdBindPipeline(buffer, (VkPipelineBindPoint)bp, (VkPipeline)handle);
                else
                    mvk_unsupported(&call, "vkCmdBindPipeline");
                if (pid && bp == VK_PIPELINE_BIND_POINT_GRAPHICS && c->d12pipe)
                    mvk_d12pipe_touch(c, pid);
            }
            break;
        }
        case MVK_OP_vkCmdPushConstants: {
            if (!replay_valid_push(cmd_start, payload)) {
                call.in.error = 1;
                break;
            }
            VkPipelineLayout layout = (VkPipelineLayout)mvk_get_handle(&call.in, 0);
            VkShaderStageFlags stages = (VkShaderStageFlags)mvk_get_u32(&call.in);
            uint32_t offset = mvk_get_u32(&call.in);
            uint32_t psize = mvk_get_u32(&call.in);
            size_t len;
            const void *values = mvk_get_blob(&call.in, &len);
            if (call.in.error || !values || len != psize) {
                call.in.error = 1;
                break;
            }
            if (__builtin_expect(fn->vkCmdPushConstants != nullptr, 1))
                fn->vkCmdPushConstants(buffer, layout, stages, offset, psize, values);
            else
                mvk_unsupported(&call, "vkCmdPushConstants");
            break;
        }
        case MVK_OP_vkCmdDrawIndexed: {
            if (__builtin_expect(bad_gfx, 0)) {
                at += h.size;
                continue;
            }
            uint32_t ic = mvk_get_u32(&call.in);
            uint32_t inst = mvk_get_u32(&call.in);
            uint32_t fi = mvk_get_u32(&call.in);
            int32_t vo = (int32_t)mvk_get_u32(&call.in);
            uint32_t finst = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdDrawIndexed != nullptr, 1))
                    fn->vkCmdDrawIndexed(buffer, ic, inst, fi, vo, finst);
                else
                    mvk_unsupported(&call, "vkCmdDrawIndexed");
            }
            break;
        }
        case MVK_OP_vkCmdDraw: {
            if (__builtin_expect(bad_gfx, 0)) {
                at += h.size;
                continue;
            }
            uint32_t vc = mvk_get_u32(&call.in);
            uint32_t inst = mvk_get_u32(&call.in);
            uint32_t fv = mvk_get_u32(&call.in);
            uint32_t finst = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdDraw != nullptr, 1))
                    fn->vkCmdDraw(buffer, vc, inst, fv, finst);
                else
                    mvk_unsupported(&call, "vkCmdDraw");
            }
            break;
        }
        case MVK_OP_vkCmdDispatch: {
            if (__builtin_expect(bad_comp, 0)) {
                at += h.size;
                continue;
            }
            uint32_t x = mvk_get_u32(&call.in);
            uint32_t y = mvk_get_u32(&call.in);
            uint32_t z = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdDispatch != nullptr, 1))
                    fn->vkCmdDispatch(buffer, x, y, z);
                else
                    mvk_unsupported(&call, "vkCmdDispatch");
            }
            break;
        }
        case MVK_OP_vkCmdBindIndexBuffer: {
            VkBuffer ib = (VkBuffer)mvk_get_handle(&call.in, 0);
            VkDeviceSize off = (VkDeviceSize)mvk_get_u64(&call.in);
            VkIndexType it = (VkIndexType)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdBindIndexBuffer != nullptr, 1))
                    fn->vkCmdBindIndexBuffer(buffer, ib, off, it);
                else
                    mvk_unsupported(&call, "vkCmdBindIndexBuffer");
            }
            break;
        }
        case MVK_OP_vkCmdBindVertexBuffers: {
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 16u, 1)) {
                VkBuffer bufs[16];
                VkDeviceSize offs[16];
                const VkBuffer *pbufs = nullptr;
                const VkDeviceSize *poffs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < count; i++)
                        bufs[i] = (VkBuffer)mvk_get_handle(&call.in, 0);
                    pbufs = bufs;
                }
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, offs, (size_t)count * sizeof(VkDeviceSize));
                    poffs = offs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdBindVertexBuffers != nullptr, 1))
                        fn->vkCmdBindVertexBuffers(buffer, first, count, pbufs, poffs);
                    else
                        mvk_unsupported(&call, "vkCmdBindVertexBuffers");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdBeginRenderPass: {
            uint32_t pres = mvk_get_u32(&call.in);
            bool fast_ok = pres != 0 && mvk_get_u32(&call.in) == 0;
            VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            VkClearValue clears[8];
            if (fast_ok) {
                bi.renderPass = (VkRenderPass)mvk_get_handle(&call.in, 0);
                bi.framebuffer = (VkFramebuffer)mvk_get_handle(&call.in, 0);
                bi.renderArea.offset.x = (int32_t)mvk_get_u32(&call.in);
                bi.renderArea.offset.y = (int32_t)mvk_get_u32(&call.in);
                bi.renderArea.extent.width = mvk_get_u32(&call.in);
                bi.renderArea.extent.height = mvk_get_u32(&call.in);
                bi.clearValueCount = mvk_get_u32(&call.in);
                if (mvk_get_u32(&call.in)) {
                    if (bi.clearValueCount > 8u) {
                        fast_ok = false;
                    } else {
                        mvk_get_bytes(&call.in, clears, (size_t)bi.clearValueCount * sizeof(VkClearValue));
                        bi.pClearValues = clears;
                    }
                }
            }
            if (__builtin_expect(fast_ok, 1)) {
                VkSubpassContents contents = (VkSubpassContents)mvk_get_u32(&call.in);
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdBeginRenderPass != nullptr, 1))
                        fn->vkCmdBeginRenderPass(buffer, &bi, contents);
                    else
                        mvk_unsupported(&call, "vkCmdBeginRenderPass");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdEndRenderPass: {
            if (__builtin_expect(fn->vkCmdEndRenderPass != nullptr, 1))
                fn->vkCmdEndRenderPass(buffer);
            else
                mvk_unsupported(&call, "vkCmdEndRenderPass");
            break;
        }
        case MVK_OP_vkCmdPipelineBarrier: {
            VkPipelineStageFlags src_s = (VkPipelineStageFlags)mvk_get_u32(&call.in);
            VkPipelineStageFlags dst_s = (VkPipelineStageFlags)mvk_get_u32(&call.in);
            VkDependencyFlags dep_f = (VkDependencyFlags)mvk_get_u32(&call.in);
            uint32_t mb_n = mvk_get_u32(&call.in);
            bool fast_ok = true;
            VkMemoryBarrier mbs[8];
            VkBufferMemoryBarrier bbs[8];
            VkImageMemoryBarrier ibs[8];
            const VkMemoryBarrier *pmbs = nullptr;
            const VkBufferMemoryBarrier *pbbs = nullptr;
            const VkImageMemoryBarrier *pibs = nullptr;
            if (mvk_get_u32(&call.in)) {
                if (mb_n > 8u) {
                    fast_ok = false;
                } else {
                    for (uint32_t i = 0; i < mb_n; i++) {
                        if (mvk_get_u32(&call.in) != 0) {
                            fast_ok = false;
                            break;
                        }
                        mbs[i].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                        mbs[i].pNext = nullptr;
                        mbs[i].srcAccessMask = (VkAccessFlags)mvk_get_u32(&call.in);
                        mbs[i].dstAccessMask = (VkAccessFlags)mvk_get_u32(&call.in);
                    }
                    pmbs = mbs;
                }
            }
            uint32_t bb_n = 0;
            if (fast_ok) {
                bb_n = mvk_get_u32(&call.in);
                if (mvk_get_u32(&call.in)) {
                    if (bb_n > 8u) {
                        fast_ok = false;
                    } else {
                        for (uint32_t i = 0; i < bb_n; i++) {
                            if (mvk_get_u32(&call.in) != 0) {
                                fast_ok = false;
                                break;
                            }
                            bbs[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                            bbs[i].pNext = nullptr;
                            bbs[i].srcAccessMask = (VkAccessFlags)mvk_get_u32(&call.in);
                            bbs[i].dstAccessMask = (VkAccessFlags)mvk_get_u32(&call.in);
                            bbs[i].srcQueueFamilyIndex = mvk_get_u32(&call.in);
                            bbs[i].dstQueueFamilyIndex = mvk_get_u32(&call.in);
                            bbs[i].buffer = (VkBuffer)mvk_get_handle(&call.in, 0);
                            bbs[i].offset = mvk_get_u64(&call.in);
                            bbs[i].size = mvk_get_u64(&call.in);
                        }
                        pbbs = bbs;
                    }
                }
            }
            uint32_t ib_n = 0;
            if (fast_ok) {
                ib_n = mvk_get_u32(&call.in);
                if (mvk_get_u32(&call.in)) {
                    if (ib_n > 8u) {
                        fast_ok = false;
                    } else {
                        for (uint32_t i = 0; i < ib_n; i++) {
                            if (mvk_get_u32(&call.in) != 0) {
                                fast_ok = false;
                                break;
                            }
                            ibs[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                            ibs[i].pNext = nullptr;
                            ibs[i].srcAccessMask = (VkAccessFlags)mvk_get_u32(&call.in);
                            ibs[i].dstAccessMask = (VkAccessFlags)mvk_get_u32(&call.in);
                            ibs[i].oldLayout = (VkImageLayout)mvk_get_u32(&call.in);
                            ibs[i].newLayout = (VkImageLayout)mvk_get_u32(&call.in);
                            ibs[i].srcQueueFamilyIndex = mvk_get_u32(&call.in);
                            ibs[i].dstQueueFamilyIndex = mvk_get_u32(&call.in);
                            ibs[i].image = (VkImage)mvk_get_handle(&call.in, 0);
                            ibs[i].subresourceRange.aspectMask = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.baseMipLevel = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.levelCount = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.baseArrayLayer = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.layerCount = mvk_get_u32(&call.in);
                        }
                        pibs = ibs;
                    }
                }
            }
            if (__builtin_expect(fast_ok, 1)) {
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdPipelineBarrier != nullptr, 1))
                        fn->vkCmdPipelineBarrier(buffer, src_s, dst_s, dep_f, mb_n, pmbs, bb_n, pbbs, ib_n, pibs);
                    else
                        mvk_unsupported(&call, "vkCmdPipelineBarrier");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdBindVertexBuffers2: {
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 16u, 1)) {
                VkBuffer bufs[16];
                VkDeviceSize offs[16], sizes[16], strides[16];
                VkBuffer *pbufs = nullptr;
                VkDeviceSize *poffs = nullptr, *psizes = nullptr, *pstrides = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < count; i++)
                        bufs[i] = (VkBuffer)mvk_get_handle(&call.in, 0);
                    pbufs = bufs;
                }
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, offs, (size_t)count * sizeof(VkDeviceSize));
                    poffs = offs;
                }
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, sizes, (size_t)count * sizeof(VkDeviceSize));
                    psizes = sizes;
                }
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, strides, (size_t)count * sizeof(VkDeviceSize));
                    pstrides = strides;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdBindVertexBuffers2 != nullptr, 1))
                        fn->vkCmdBindVertexBuffers2(buffer, first, count, pbufs, poffs, psizes, pstrides);
                    else
                        mvk_unsupported(&call, "vkCmdBindVertexBuffers2");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdSetDescriptorBufferOffsetsEXT: {
            VkPipelineBindPoint bp = (VkPipelineBindPoint)mvk_get_u32(&call.in);
            VkPipelineLayout layout = (VkPipelineLayout)mvk_get_handle(&call.in, 0);
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 8u, 1)) {
                uint32_t idxs[8];
                VkDeviceSize offs[8];
                const uint32_t *pidxs = nullptr;
                const VkDeviceSize *poffs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, idxs, (size_t)count * sizeof(uint32_t));
                    pidxs = idxs;
                }
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, offs, (size_t)count * sizeof(VkDeviceSize));
                    poffs = offs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdSetDescriptorBufferOffsetsEXT != nullptr, 1))
                        fn->vkCmdSetDescriptorBufferOffsetsEXT(buffer, bp, layout, first, count, pidxs, poffs);
                    else
                        mvk_unsupported(&call, "vkCmdSetDescriptorBufferOffsetsEXT");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdBindDescriptorBufferEmbeddedSamplersEXT: {
            VkPipelineBindPoint bp = (VkPipelineBindPoint)mvk_get_u32(&call.in);
            VkPipelineLayout layout = (VkPipelineLayout)mvk_get_handle(&call.in, 0);
            uint32_t set = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdBindDescriptorBufferEmbeddedSamplersEXT != nullptr, 1))
                    fn->vkCmdBindDescriptorBufferEmbeddedSamplersEXT(buffer, bp, layout, set);
                else
                    mvk_unsupported(&call, "vkCmdBindDescriptorBufferEmbeddedSamplersEXT");
            }
            break;
        }
        case MVK_OP_vkCmdBindDescriptorSets: {
            ReplaySets b;
            if (!replay_decode_sets(cmd_start, payload, &b)) {
                call.in.error = 1;
                break;
            }
            if (b.count > 8 || b.dynamic > 16) {
                uint64_t need = b.has_sets ? replay_array_bytes(b.count, sizeof(VkDescriptorSet)) : 0;
                if (b.has_offsets)
                    need += replay_array_bytes(b.dynamic, sizeof(uint32_t));
                if (need > call.in.arena_size) {
                    call.in.error = 1;
                    break;
                }
                mvk_generated_commands[h.op](&call);
                break;
            }

            VkPipelineBindPoint bp = (VkPipelineBindPoint)mvk_get_u32(&call.in);
            VkPipelineLayout layout = (VkPipelineLayout)mvk_get_handle(&call.in, 0);
            uint32_t first = mvk_get_u32(&call.in);
            VkDescriptorSet sets[8];
            uint32_t offsets[16];
            call.in.p = cmd_start + 28; /* count and presence already decoded */
            for (uint32_t i = 0; i < b.count; i++)
                sets[i] = (VkDescriptorSet)mvk_get_handle(&call.in, 0);
            call.in.p = b.offsets;
            if (b.has_offsets)
                mvk_get_bytes(&call.in, offsets, (size_t)b.dynamic * sizeof(*offsets));
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdBindDescriptorSets != nullptr, 1))
                    fn->vkCmdBindDescriptorSets(buffer, bp, layout, first, b.count, b.has_sets ? sets : nullptr,
                                                b.dynamic, b.has_offsets ? offsets : nullptr);
                else
                    mvk_unsupported(&call, "vkCmdBindDescriptorSets");
            }
            break;
        }
        case MVK_OP_vkCmdPipelineBarrier2: {
            uint32_t pres = mvk_get_u32(&call.in);
            if (__builtin_expect(!pres, 0)) {
                if (!call.in.error && fn->vkCmdPipelineBarrier2)
                    fn->vkCmdPipelineBarrier2(buffer, nullptr);
                break;
            }
            bool fast_ok = (mvk_get_u32(&call.in) == 0);
            VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            VkMemoryBarrier2 mbs[8];
            VkBufferMemoryBarrier2 bbs[8];
            VkImageMemoryBarrier2 ibs[8];
            if (fast_ok) {
                dep.dependencyFlags = (VkDependencyFlags)mvk_get_u32(&call.in);
                dep.memoryBarrierCount = mvk_get_u32(&call.in);
                if (mvk_get_u32(&call.in)) {
                    if (dep.memoryBarrierCount > 8u) {
                        fast_ok = false;
                    } else {
                        for (uint32_t i = 0; i < dep.memoryBarrierCount; i++) {
                            if (mvk_get_u32(&call.in) != 0) {
                                fast_ok = false;
                                break;
                            }
                            mbs[i].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                            mbs[i].pNext = nullptr;
                            mbs[i].srcStageMask = mvk_get_u64(&call.in);
                            mbs[i].srcAccessMask = mvk_get_u64(&call.in);
                            mbs[i].dstStageMask = mvk_get_u64(&call.in);
                            mbs[i].dstAccessMask = mvk_get_u64(&call.in);
                        }
                        dep.pMemoryBarriers = mbs;
                    }
                }
            }
            if (fast_ok) {
                dep.bufferMemoryBarrierCount = mvk_get_u32(&call.in);
                if (mvk_get_u32(&call.in)) {
                    if (dep.bufferMemoryBarrierCount > 8u) {
                        fast_ok = false;
                    } else {
                        for (uint32_t i = 0; i < dep.bufferMemoryBarrierCount; i++) {
                            if (mvk_get_u32(&call.in) != 0) {
                                fast_ok = false;
                                break;
                            }
                            bbs[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
                            bbs[i].pNext = nullptr;
                            bbs[i].srcStageMask = mvk_get_u64(&call.in);
                            bbs[i].srcAccessMask = mvk_get_u64(&call.in);
                            bbs[i].dstStageMask = mvk_get_u64(&call.in);
                            bbs[i].dstAccessMask = mvk_get_u64(&call.in);
                            bbs[i].srcQueueFamilyIndex = mvk_get_u32(&call.in);
                            bbs[i].dstQueueFamilyIndex = mvk_get_u32(&call.in);
                            bbs[i].buffer = (VkBuffer)mvk_get_handle(&call.in, 0);
                            bbs[i].offset = mvk_get_u64(&call.in);
                            bbs[i].size = mvk_get_u64(&call.in);
                        }
                        dep.pBufferMemoryBarriers = bbs;
                    }
                }
            }
            if (fast_ok) {
                dep.imageMemoryBarrierCount = mvk_get_u32(&call.in);
                if (mvk_get_u32(&call.in)) {
                    if (dep.imageMemoryBarrierCount > 8u) {
                        fast_ok = false;
                    } else {
                        for (uint32_t i = 0; i < dep.imageMemoryBarrierCount; i++) {
                            if (mvk_get_u32(&call.in) != 0) {
                                fast_ok = false;
                                break;
                            }
                            ibs[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                            ibs[i].pNext = nullptr;
                            ibs[i].srcStageMask = mvk_get_u64(&call.in);
                            ibs[i].srcAccessMask = mvk_get_u64(&call.in);
                            ibs[i].dstStageMask = mvk_get_u64(&call.in);
                            ibs[i].dstAccessMask = mvk_get_u64(&call.in);
                            ibs[i].oldLayout = (VkImageLayout)mvk_get_u32(&call.in);
                            ibs[i].newLayout = (VkImageLayout)mvk_get_u32(&call.in);
                            ibs[i].srcQueueFamilyIndex = mvk_get_u32(&call.in);
                            ibs[i].dstQueueFamilyIndex = mvk_get_u32(&call.in);
                            ibs[i].image = (VkImage)mvk_get_handle(&call.in, 0);
                            ibs[i].subresourceRange.aspectMask = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.baseMipLevel = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.levelCount = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.baseArrayLayer = mvk_get_u32(&call.in);
                            ibs[i].subresourceRange.layerCount = mvk_get_u32(&call.in);
                        }
                        dep.pImageMemoryBarriers = ibs;
                    }
                }
            }
            if (__builtin_expect(fast_ok, 1)) {
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdPipelineBarrier2 != nullptr, 1))
                        fn->vkCmdPipelineBarrier2(buffer, &dep);
                    else
                        mvk_unsupported(&call, "vkCmdPipelineBarrier2");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdClearColorImage: {
            VkImage img = (VkImage)mvk_get_handle(&call.in, 0);
            VkImageLayout layout = (VkImageLayout)mvk_get_u32(&call.in);
            VkClearColorValue color;
            const VkClearColorValue *pcolor = nullptr;
            if (mvk_get_u32(&call.in)) {
                mvk_get_bytes(&call.in, &color, sizeof(color));
                pcolor = &color;
            }
            uint32_t rcount = mvk_get_u32(&call.in);
            if (__builtin_expect(rcount <= 4u, 1)) {
                VkImageSubresourceRange ranges[4];
                const VkImageSubresourceRange *pranges = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < rcount; i++) {
                        ranges[i].aspectMask = mvk_get_u32(&call.in);
                        ranges[i].baseMipLevel = mvk_get_u32(&call.in);
                        ranges[i].levelCount = mvk_get_u32(&call.in);
                        ranges[i].baseArrayLayer = mvk_get_u32(&call.in);
                        ranges[i].layerCount = mvk_get_u32(&call.in);
                    }
                    pranges = ranges;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdClearColorImage != nullptr, 1))
                        fn->vkCmdClearColorImage(buffer, img, layout, pcolor, rcount, pranges);
                    else
                        mvk_unsupported(&call, "vkCmdClearColorImage");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdCopyBuffer: {
            VkBuffer src = (VkBuffer)mvk_get_handle(&call.in, 0);
            VkBuffer dst = (VkBuffer)mvk_get_handle(&call.in, 0);
            uint32_t rcount = mvk_get_u32(&call.in);
            if (__builtin_expect(rcount <= 16u, 1)) {
                VkBufferCopy regs[16];
                const VkBufferCopy *pregs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < rcount; i++) {
                        regs[i].srcOffset = mvk_get_u64(&call.in);
                        regs[i].dstOffset = mvk_get_u64(&call.in);
                        regs[i].size = mvk_get_u64(&call.in);
                    }
                    pregs = regs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdCopyBuffer != nullptr, 1))
                        fn->vkCmdCopyBuffer(buffer, src, dst, rcount, pregs);
                    else
                        mvk_unsupported(&call, "vkCmdCopyBuffer");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdWriteTimestamp2: {
            VkPipelineStageFlags2 stage = mvk_get_u64(&call.in);
            VkQueryPool qp = (VkQueryPool)mvk_get_handle(&call.in, 0);
            uint32_t query = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdWriteTimestamp2 != nullptr, 1))
                    fn->vkCmdWriteTimestamp2(buffer, stage, qp, query);
                else
                    mvk_unsupported(&call, "vkCmdWriteTimestamp2");
            }
            break;
        }
        case MVK_OP_vkCmdResetQueryPool: {
            VkQueryPool qp = (VkQueryPool)mvk_get_handle(&call.in, 0);
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdResetQueryPool != nullptr, 1))
                    fn->vkCmdResetQueryPool(buffer, qp, first, count);
                else
                    mvk_unsupported(&call, "vkCmdResetQueryPool");
            }
            break;
        }
        case MVK_OP_vkCmdCopyQueryPoolResults: {
            VkQueryPool qp = (VkQueryPool)mvk_get_handle(&call.in, 0);
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            VkBuffer dst = (VkBuffer)mvk_get_handle(&call.in, 0);
            VkDeviceSize off = mvk_get_u64(&call.in);
            VkDeviceSize stride = mvk_get_u64(&call.in);
            VkQueryResultFlags flags = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdCopyQueryPoolResults != nullptr, 1))
                    fn->vkCmdCopyQueryPoolResults(buffer, qp, first, count, dst, off, stride, flags);
                else
                    mvk_unsupported(&call, "vkCmdCopyQueryPoolResults");
            }
            break;
        }
        case MVK_OP_vkCmdSetViewport: {
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 8u, 1)) {
                VkViewport vps[8];
                const VkViewport *pvps = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < count; i++) {
                        vps[i].x = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].y = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].width = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].height = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].minDepth = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].maxDepth = mvk_bits_f32(mvk_get_u32(&call.in));
                    }
                    pvps = vps;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdSetViewport != nullptr, 1))
                        fn->vkCmdSetViewport(buffer, first, count, pvps);
                    else
                        mvk_unsupported(&call, "vkCmdSetViewport");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdSetViewportWithCount: {
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 8u, 1)) {
                VkViewport vps[8];
                const VkViewport *pvps = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < count; i++) {
                        vps[i].x = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].y = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].width = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].height = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].minDepth = mvk_bits_f32(mvk_get_u32(&call.in));
                        vps[i].maxDepth = mvk_bits_f32(mvk_get_u32(&call.in));
                    }
                    pvps = vps;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdSetViewportWithCount != nullptr, 1))
                        fn->vkCmdSetViewportWithCount(buffer, count, pvps);
                    else
                        mvk_unsupported(&call, "vkCmdSetViewportWithCount");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdSetScissor: {
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 8u, 1)) {
                VkRect2D scs[8];
                const VkRect2D *pscs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < count; i++) {
                        scs[i].offset.x = (int32_t)mvk_get_u32(&call.in);
                        scs[i].offset.y = (int32_t)mvk_get_u32(&call.in);
                        scs[i].extent.width = mvk_get_u32(&call.in);
                        scs[i].extent.height = mvk_get_u32(&call.in);
                    }
                    pscs = scs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdSetScissor != nullptr, 1))
                        fn->vkCmdSetScissor(buffer, first, count, pscs);
                    else
                        mvk_unsupported(&call, "vkCmdSetScissor");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdSetScissorWithCount: {
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 8u, 1)) {
                VkRect2D scs[8];
                const VkRect2D *pscs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < count; i++) {
                        scs[i].offset.x = (int32_t)mvk_get_u32(&call.in);
                        scs[i].offset.y = (int32_t)mvk_get_u32(&call.in);
                        scs[i].extent.width = mvk_get_u32(&call.in);
                        scs[i].extent.height = mvk_get_u32(&call.in);
                    }
                    pscs = scs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdSetScissorWithCount != nullptr, 1))
                        fn->vkCmdSetScissorWithCount(buffer, count, pscs);
                    else
                        mvk_unsupported(&call, "vkCmdSetScissorWithCount");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdEndRendering: {
            if (__builtin_expect(fn->vkCmdEndRendering != nullptr, 1)) {
                fn->vkCmdEndRendering(buffer);
                in_rendering = false;
            } else {
                mvk_unsupported(&call, "vkCmdEndRendering");
            }
            break;
        }
        case MVK_OP_vkCmdBeginRendering: {
            uint32_t pres = mvk_get_u32(&call.in);
            if (__builtin_expect(!pres, 0)) {
                if (!call.in.error && fn->vkCmdBeginRendering) {
                    fn->vkCmdBeginRendering(buffer, nullptr);
                    in_rendering = true;
                }
                break;
            }
            bool fast_ok = (mvk_get_u32(&call.in) == 0);
            VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
            VkRenderingAttachmentInfo cols[8];
            VkRenderingAttachmentInfo depth, stencil;
            if (fast_ok) {
                ri.flags = (VkRenderingFlags)mvk_get_u32(&call.in);
                ri.renderArea.offset.x = (int32_t)mvk_get_u32(&call.in);
                ri.renderArea.offset.y = (int32_t)mvk_get_u32(&call.in);
                ri.renderArea.extent.width = mvk_get_u32(&call.in);
                ri.renderArea.extent.height = mvk_get_u32(&call.in);
                ri.layerCount = mvk_get_u32(&call.in);
                ri.viewMask = mvk_get_u32(&call.in);
                ri.colorAttachmentCount = mvk_get_u32(&call.in);
                if (mvk_get_u32(&call.in)) {
                    if (ri.colorAttachmentCount > 8u) {
                        fast_ok = false;
                    } else {
                        for (uint32_t i = 0; i < ri.colorAttachmentCount; i++) {
                            if (mvk_get_u32(&call.in) != 0) {
                                fast_ok = false;
                                break;
                            }
                            cols[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                            cols[i].pNext = nullptr;
                            cols[i].imageView = (VkImageView)mvk_get_handle(&call.in, 0);
                            cols[i].imageLayout = (VkImageLayout)mvk_get_u32(&call.in);
                            cols[i].resolveMode = (VkResolveModeFlagBits)mvk_get_u32(&call.in);
                            cols[i].resolveImageView = (VkImageView)mvk_get_handle(&call.in, 0);
                            cols[i].resolveImageLayout = (VkImageLayout)mvk_get_u32(&call.in);
                            cols[i].loadOp = (VkAttachmentLoadOp)mvk_get_u32(&call.in);
                            cols[i].storeOp = (VkAttachmentStoreOp)mvk_get_u32(&call.in);
                            mvk_get_bytes(&call.in, &cols[i].clearValue, sizeof(cols[i].clearValue));
                        }
                        ri.pColorAttachments = cols;
                    }
                }
            }
            if (fast_ok && mvk_get_u32(&call.in)) {
                if (mvk_get_u32(&call.in) != 0) {
                    fast_ok = false;
                } else {
                    depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                    depth.pNext = nullptr;
                    depth.imageView = (VkImageView)mvk_get_handle(&call.in, 0);
                    depth.imageLayout = (VkImageLayout)mvk_get_u32(&call.in);
                    depth.resolveMode = (VkResolveModeFlagBits)mvk_get_u32(&call.in);
                    depth.resolveImageView = (VkImageView)mvk_get_handle(&call.in, 0);
                    depth.resolveImageLayout = (VkImageLayout)mvk_get_u32(&call.in);
                    depth.loadOp = (VkAttachmentLoadOp)mvk_get_u32(&call.in);
                    depth.storeOp = (VkAttachmentStoreOp)mvk_get_u32(&call.in);
                    mvk_get_bytes(&call.in, &depth.clearValue, sizeof(depth.clearValue));
                    ri.pDepthAttachment = &depth;
                }
            }
            if (fast_ok && mvk_get_u32(&call.in)) {
                if (mvk_get_u32(&call.in) != 0) {
                    fast_ok = false;
                } else {
                    stencil.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                    stencil.pNext = nullptr;
                    stencil.imageView = (VkImageView)mvk_get_handle(&call.in, 0);
                    stencil.imageLayout = (VkImageLayout)mvk_get_u32(&call.in);
                    stencil.resolveMode = (VkResolveModeFlagBits)mvk_get_u32(&call.in);
                    stencil.resolveImageView = (VkImageView)mvk_get_handle(&call.in, 0);
                    stencil.resolveImageLayout = (VkImageLayout)mvk_get_u32(&call.in);
                    stencil.loadOp = (VkAttachmentLoadOp)mvk_get_u32(&call.in);
                    stencil.storeOp = (VkAttachmentStoreOp)mvk_get_u32(&call.in);
                    mvk_get_bytes(&call.in, &stencil.clearValue, sizeof(stencil.clearValue));
                    ri.pStencilAttachment = &stencil;
                }
            }
            if (__builtin_expect(fast_ok, 1)) {
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdBeginRendering != nullptr, 1)) {
                        fn->vkCmdBeginRendering(buffer, &ri);
                        in_rendering = true;
                    } else {
                        mvk_unsupported(&call, "vkCmdBeginRendering");
                    }
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
                if (!call.in.error)
                    in_rendering = true;
            }
            break;
        }
        case MVK_OP_vkCmdCopyBufferToImage: {
            VkBuffer src = (VkBuffer)mvk_get_handle(&call.in, 0);
            VkImage dst = (VkImage)mvk_get_handle(&call.in, 0);
            VkImageLayout layout = (VkImageLayout)mvk_get_u32(&call.in);
            uint32_t rcount = mvk_get_u32(&call.in);
            if (__builtin_expect(rcount <= 8u, 1)) {
                VkBufferImageCopy regs[8];
                const VkBufferImageCopy *pregs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < rcount; i++) {
                        regs[i].bufferOffset = mvk_get_u64(&call.in);
                        regs[i].bufferRowLength = mvk_get_u32(&call.in);
                        regs[i].bufferImageHeight = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.aspectMask = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.mipLevel = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.baseArrayLayer = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.layerCount = mvk_get_u32(&call.in);
                        regs[i].imageOffset.x = (int32_t)mvk_get_u32(&call.in);
                        regs[i].imageOffset.y = (int32_t)mvk_get_u32(&call.in);
                        regs[i].imageOffset.z = (int32_t)mvk_get_u32(&call.in);
                        regs[i].imageExtent.width = mvk_get_u32(&call.in);
                        regs[i].imageExtent.height = mvk_get_u32(&call.in);
                        regs[i].imageExtent.depth = mvk_get_u32(&call.in);
                    }
                    pregs = regs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdCopyBufferToImage != nullptr, 1))
                        fn->vkCmdCopyBufferToImage(buffer, src, dst, layout, rcount, pregs);
                    else
                        mvk_unsupported(&call, "vkCmdCopyBufferToImage");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdCopyImageToBuffer: {
            VkImage src = (VkImage)mvk_get_handle(&call.in, 0);
            VkImageLayout layout = (VkImageLayout)mvk_get_u32(&call.in);
            VkBuffer dst = (VkBuffer)mvk_get_handle(&call.in, 0);
            uint32_t rcount = mvk_get_u32(&call.in);
            if (__builtin_expect(rcount <= 8u, 1)) {
                VkBufferImageCopy regs[8];
                const VkBufferImageCopy *pregs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < rcount; i++) {
                        regs[i].bufferOffset = mvk_get_u64(&call.in);
                        regs[i].bufferRowLength = mvk_get_u32(&call.in);
                        regs[i].bufferImageHeight = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.aspectMask = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.mipLevel = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.baseArrayLayer = mvk_get_u32(&call.in);
                        regs[i].imageSubresource.layerCount = mvk_get_u32(&call.in);
                        regs[i].imageOffset.x = (int32_t)mvk_get_u32(&call.in);
                        regs[i].imageOffset.y = (int32_t)mvk_get_u32(&call.in);
                        regs[i].imageOffset.z = (int32_t)mvk_get_u32(&call.in);
                        regs[i].imageExtent.width = mvk_get_u32(&call.in);
                        regs[i].imageExtent.height = mvk_get_u32(&call.in);
                        regs[i].imageExtent.depth = mvk_get_u32(&call.in);
                    }
                    pregs = regs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdCopyImageToBuffer != nullptr, 1))
                        fn->vkCmdCopyImageToBuffer(buffer, src, layout, dst, rcount, pregs);
                    else
                        mvk_unsupported(&call, "vkCmdCopyImageToBuffer");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdCopyImage: {
            VkImage src = (VkImage)mvk_get_handle(&call.in, 0);
            VkImageLayout sl = (VkImageLayout)mvk_get_u32(&call.in);
            VkImage dst = (VkImage)mvk_get_handle(&call.in, 0);
            VkImageLayout dl = (VkImageLayout)mvk_get_u32(&call.in);
            uint32_t rcount = mvk_get_u32(&call.in);
            if (__builtin_expect(rcount <= 8u, 1)) {
                VkImageCopy regs[8];
                const VkImageCopy *pregs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < rcount; i++) {
                        regs[i].srcSubresource.aspectMask = mvk_get_u32(&call.in);
                        regs[i].srcSubresource.mipLevel = mvk_get_u32(&call.in);
                        regs[i].srcSubresource.baseArrayLayer = mvk_get_u32(&call.in);
                        regs[i].srcSubresource.layerCount = mvk_get_u32(&call.in);
                        regs[i].srcOffset.x = (int32_t)mvk_get_u32(&call.in);
                        regs[i].srcOffset.y = (int32_t)mvk_get_u32(&call.in);
                        regs[i].srcOffset.z = (int32_t)mvk_get_u32(&call.in);
                        regs[i].dstSubresource.aspectMask = mvk_get_u32(&call.in);
                        regs[i].dstSubresource.mipLevel = mvk_get_u32(&call.in);
                        regs[i].dstSubresource.baseArrayLayer = mvk_get_u32(&call.in);
                        regs[i].dstSubresource.layerCount = mvk_get_u32(&call.in);
                        regs[i].dstOffset.x = (int32_t)mvk_get_u32(&call.in);
                        regs[i].dstOffset.y = (int32_t)mvk_get_u32(&call.in);
                        regs[i].dstOffset.z = (int32_t)mvk_get_u32(&call.in);
                        regs[i].extent.width = mvk_get_u32(&call.in);
                        regs[i].extent.height = mvk_get_u32(&call.in);
                        regs[i].extent.depth = mvk_get_u32(&call.in);
                    }
                    pregs = regs;
                }
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdCopyImage != nullptr, 1))
                        fn->vkCmdCopyImage(buffer, src, sl, dst, dl, rcount, pregs);
                    else
                        mvk_unsupported(&call, "vkCmdCopyImage");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdBlitImage: {
            VkImage src = (VkImage)mvk_get_handle(&call.in, 0);
            VkImageLayout sl = (VkImageLayout)mvk_get_u32(&call.in);
            VkImage dst = (VkImage)mvk_get_handle(&call.in, 0);
            VkImageLayout dl = (VkImageLayout)mvk_get_u32(&call.in);
            uint32_t rcount = mvk_get_u32(&call.in);
            if (__builtin_expect(rcount <= 8u, 1)) {
                VkImageBlit regs[8];
                const VkImageBlit *pregs = nullptr;
                if (mvk_get_u32(&call.in)) {
                    for (uint32_t i = 0; i < rcount; i++) {
                        regs[i].srcSubresource.aspectMask = mvk_get_u32(&call.in);
                        regs[i].srcSubresource.mipLevel = mvk_get_u32(&call.in);
                        regs[i].srcSubresource.baseArrayLayer = mvk_get_u32(&call.in);
                        regs[i].srcSubresource.layerCount = mvk_get_u32(&call.in);
                        mvk_get_bytes(&call.in, regs[i].srcOffsets, sizeof(regs[i].srcOffsets));
                        regs[i].dstSubresource.aspectMask = mvk_get_u32(&call.in);
                        regs[i].dstSubresource.mipLevel = mvk_get_u32(&call.in);
                        regs[i].dstSubresource.baseArrayLayer = mvk_get_u32(&call.in);
                        regs[i].dstSubresource.layerCount = mvk_get_u32(&call.in);
                        mvk_get_bytes(&call.in, regs[i].dstOffsets, sizeof(regs[i].dstOffsets));
                    }
                    pregs = regs;
                }
                VkFilter filter = (VkFilter)mvk_get_u32(&call.in);
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdBlitImage != nullptr, 1))
                        fn->vkCmdBlitImage(buffer, src, sl, dst, dl, rcount, pregs, filter);
                    else
                        mvk_unsupported(&call, "vkCmdBlitImage");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdPushDescriptorSet: {
            VkPipelineBindPoint bp = (VkPipelineBindPoint)mvk_get_u32(&call.in);
            VkPipelineLayout layout = (VkPipelineLayout)mvk_get_handle(&call.in, 0);
            uint32_t set = mvk_get_u32(&call.in);
            uint32_t wcount = mvk_get_u32(&call.in);
            uint32_t pres = mvk_get_u32(&call.in);
            bool fast_ok = !pres || wcount <= 16u;
            VkWriteDescriptorSet writes[16];
            VkDescriptorBufferInfo bufs[16];
            if (fast_ok && pres) {
                for (uint32_t i = 0; i < wcount; i++) {
                    if (mvk_get_u32(&call.in) != 0) {
                        fast_ok = false;
                        break;
                    }
                    writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    writes[i].pNext = nullptr;
                    writes[i].dstSet = (VkDescriptorSet)mvk_get_handle(&call.in, 0);
                    writes[i].dstBinding = mvk_get_u32(&call.in);
                    writes[i].dstArrayElement = mvk_get_u32(&call.in);
                    writes[i].descriptorCount = mvk_get_u32(&call.in);
                    writes[i].descriptorType = (VkDescriptorType)mvk_get_u32(&call.in);
                    writes[i].pImageInfo = nullptr;
                    writes[i].pBufferInfo = nullptr;
                    writes[i].pTexelBufferView = nullptr;
                    uint32_t has_img = mvk_get_u32(&call.in);
                    if (has_img || writes[i].descriptorCount != 1u) {
                        fast_ok = false;
                        break;
                    }
                    if (mvk_get_u32(&call.in)) {
                        bufs[i].buffer = (VkBuffer)mvk_get_handle(&call.in, 0);
                        bufs[i].offset = mvk_get_u64(&call.in);
                        bufs[i].range = mvk_get_u64(&call.in);
                        writes[i].pBufferInfo = &bufs[i];
                    }
                    if (mvk_get_u32(&call.in)) {
                        fast_ok = false;
                        break;
                    }
                }
            }
            if (__builtin_expect(fast_ok, 1)) {
                if (__builtin_expect(!call.in.error, 1)) {
                    if (__builtin_expect(fn->vkCmdPushDescriptorSet != nullptr, 1))
                        fn->vkCmdPushDescriptorSet(buffer, bp, layout, set, wcount, pres ? writes : nullptr);
                    else
                        mvk_unsupported(&call, "vkCmdPushDescriptorSet");
                }
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdBindShadersEXT: {
            uint32_t scount = mvk_get_u32(&call.in);
            VkShaderStageFlagBits local_stages[8], *stages = local_stages;
            VkShaderEXT local_shaders[8], *shaders = local_shaders;
            if (__builtin_expect(scount > 8u, 0)) {
                stages = mvk_alloc(&call.in, (size_t)scount * sizeof(*stages));
                shaders = mvk_alloc(&call.in, (size_t)scount * sizeof(*shaders));
                if (call.in.error)
                    break;
            }
            if (mvk_get_u32(&call.in))
                mvk_get_bytes(&call.in, stages, (size_t)scount * sizeof(*stages));
            else
                stages = nullptr;
            if (mvk_get_u32(&call.in)) {
                for (uint32_t i = 0; i < scount; i++)
                    shaders[i] = (VkShaderEXT)mvk_get_handle(&call.in, 0);
            } else {
                shaders = nullptr;
            }
            if (__builtin_expect(!call.in.error && stages, 1)) {
                if (__builtin_expect(fn->vkCmdBindShadersEXT != nullptr, 1)) {
                    fn->vkCmdBindShadersEXT(buffer, scount, stages, shaders);
                    /* An unbind or a compute-only bind cannot recover graphics draws. */
                    if (bad_gfx && shaders) {
                        for (uint32_t i = 0; i < scount; i++)
                            if (shaders[i] && (stages[i] & (VK_SHADER_STAGE_ALL_GRAPHICS |
                                                           VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT)))
                                bad_gfx = false;
                    }
                } else {
                    mvk_unsupported(&call, "vkCmdBindShadersEXT");
                }
            }
            break;
        }
        case MVK_OP_vkCmdSetCullMode: {
            VkCullModeFlags cm = (VkCullModeFlags)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetCullMode, 1))
                fn->vkCmdSetCullMode(buffer, cm);
            break;
        }
        case MVK_OP_vkCmdSetFrontFace: {
            VkFrontFace ff = (VkFrontFace)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetFrontFace, 1))
                fn->vkCmdSetFrontFace(buffer, ff);
            break;
        }
        case MVK_OP_vkCmdSetDepthTestEnable: {
            VkBool32 en = (VkBool32)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetDepthTestEnable, 1))
                fn->vkCmdSetDepthTestEnable(buffer, en);
            break;
        }
        case MVK_OP_vkCmdSetDepthWriteEnable: {
            VkBool32 en = (VkBool32)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetDepthWriteEnable, 1))
                fn->vkCmdSetDepthWriteEnable(buffer, en);
            break;
        }
        case MVK_OP_vkCmdSetDepthCompareOp: {
            VkCompareOp op = (VkCompareOp)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetDepthCompareOp, 1))
                fn->vkCmdSetDepthCompareOp(buffer, op);
            break;
        }
        case MVK_OP_vkCmdSetStencilTestEnable: {
            VkBool32 en = (VkBool32)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetStencilTestEnable, 1))
                fn->vkCmdSetStencilTestEnable(buffer, en);
            break;
        }
        case MVK_OP_vkCmdSetRasterizerDiscardEnable: {
            VkBool32 en = (VkBool32)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetRasterizerDiscardEnable, 1))
                fn->vkCmdSetRasterizerDiscardEnable(buffer, en);
            break;
        }
        case MVK_OP_vkCmdSetDepthBiasEnable: {
            VkBool32 en = (VkBool32)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error && fn->vkCmdSetDepthBiasEnable, 1))
                fn->vkCmdSetDepthBiasEnable(buffer, en);
            break;
        }
        case MVK_OP_vkCmdSetColorBlendEnableEXT: {
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 8u, 1)) {
                VkBool32 ens[8];
                const VkBool32 *pens = nullptr;
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, ens, (size_t)count * sizeof(VkBool32));
                    pens = ens;
                }
                if (__builtin_expect(!call.in.error && fn->vkCmdSetColorBlendEnableEXT, 1))
                    fn->vkCmdSetColorBlendEnableEXT(buffer, first, count, pens);
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdSetColorWriteMaskEXT: {
            uint32_t first = mvk_get_u32(&call.in);
            uint32_t count = mvk_get_u32(&call.in);
            if (__builtin_expect(count <= 8u, 1)) {
                VkColorComponentFlags ms[8];
                const VkColorComponentFlags *pms = nullptr;
                if (mvk_get_u32(&call.in)) {
                    mvk_get_bytes(&call.in, ms, (size_t)count * sizeof(VkColorComponentFlags));
                    pms = ms;
                }
                if (__builtin_expect(!call.in.error && fn->vkCmdSetColorWriteMaskEXT, 1))
                    fn->vkCmdSetColorWriteMaskEXT(buffer, first, count, pms);
            } else {
                call.in.p = cmd_start;
                call.in.error = 0;
                mvk_generated_commands[h.op](&call);
            }
            break;
        }
        case MVK_OP_vkCmdSetPrimitiveTopology: {
            VkPrimitiveTopology topo = (VkPrimitiveTopology)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdSetPrimitiveTopology != nullptr, 1))
                    fn->vkCmdSetPrimitiveTopology(buffer, topo);
                else
                    mvk_unsupported(&call, "vkCmdSetPrimitiveTopology");
            }
            break;
        }
        case MVK_OP_vkCmdSetPrimitiveRestartEnable: {
            VkBool32 en = (VkBool32)mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdSetPrimitiveRestartEnable != nullptr, 1))
                    fn->vkCmdSetPrimitiveRestartEnable(buffer, en);
                else
                    mvk_unsupported(&call, "vkCmdSetPrimitiveRestartEnable");
            }
            break;
        }
        case MVK_OP_vkCmdDrawIndexedIndirect: {
            if (__builtin_expect(bad_gfx, 0)) {
                at += h.size;
                continue;
            }
            VkBuffer buf = (VkBuffer)mvk_get_handle(&call.in, 0);
            VkDeviceSize off = mvk_get_u64(&call.in);
            uint32_t cnt = mvk_get_u32(&call.in);
            uint32_t stride = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdDrawIndexedIndirect != nullptr, 1))
                    fn->vkCmdDrawIndexedIndirect(buffer, buf, off, cnt, stride);
                else
                    mvk_unsupported(&call, "vkCmdDrawIndexedIndirect");
            }
            break;
        }
        case MVK_OP_vkCmdDrawIndirect: {
            if (__builtin_expect(bad_gfx, 0)) {
                at += h.size;
                continue;
            }
            VkBuffer buf = (VkBuffer)mvk_get_handle(&call.in, 0);
            VkDeviceSize off = mvk_get_u64(&call.in);
            uint32_t cnt = mvk_get_u32(&call.in);
            uint32_t stride = mvk_get_u32(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdDrawIndirect != nullptr, 1))
                    fn->vkCmdDrawIndirect(buffer, buf, off, cnt, stride);
                else
                    mvk_unsupported(&call, "vkCmdDrawIndirect");
            }
            break;
        }
        case MVK_OP_vkCmdDispatchIndirect: {
            if (__builtin_expect(bad_comp, 0)) {
                at += h.size;
                continue;
            }
            VkBuffer buf = (VkBuffer)mvk_get_handle(&call.in, 0);
            VkDeviceSize off = mvk_get_u64(&call.in);
            if (__builtin_expect(!call.in.error, 1)) {
                if (__builtin_expect(fn->vkCmdDispatchIndirect != nullptr, 1))
                    fn->vkCmdDispatchIndirect(buffer, buf, off);
                else
                    mvk_unsupported(&call, "vkCmdDispatchIndirect");
            }
            break;
        }
        default:
            if (__builtin_expect(bad_gfx | bad_comp, 0) &&
                ((bad_gfx && is_gfx_draw_op(h.op)) || (bad_comp && is_comp_dispatch_op(h.op)) ||
                 h.op == MVK_OP_vkCmdExecuteGeneratedCommandsEXT)) {
                at += h.size;
                continue;
            }
            if (__builtin_expect(h.op > MVK_OP_NONE && h.op < MVK_OP_GENERATED_COUNT && mvk_generated_commands[h.op], 1)) {
                mvk_generated_commands[h.op](&call);
                if (!call.in.error) {
                    if (h.op == MVK_OP_vkCmdBeginRendering)
                        in_rendering = true;
                    else if (h.op == MVK_OP_vkCmdEndRendering || h.op == MVK_OP_vkCmdEndRendering2KHR)
                        in_rendering = false;
                }
            } else {
                mime_warn("vulkan: unknown recorded command %#x", h.op);
            }
            break;
        }

        /* stop recording after a decode failure: later commands may depend on it and crash the driver. */
        if (__builtin_expect(call.in.error, 0)) {
            mime_warn("vulkan: the rest of a command buffer is dropped");
            if (in_rendering && fn->vkCmdEndRendering) {
                fn->vkCmdEndRendering(buffer);
                in_rendering = false;
            }
            st->failed = true;
            break;
        }
        at += h.size;
    }
    st->in_rendering = in_rendering;
    st->bad_gfx = bad_gfx;
    st->bad_comp = bad_comp;
}


static void *connection_main(void *arg)
{
    MvkConnection *c = arg;
    mime_set_thread_name("mime-vulkan");
    MvkHeader *h = c->header;
    uint64_t get = h->get;
    uint64_t published_get = get;
    uint64_t last_serial = h->done;
    uint32_t busy_calls = 0;
    uint32_t burst_calls = 0;
    uint32_t spin_ns = 0;
    for (;;) {
        uint64_t put = __atomic_load_n(&h->put, __ATOMIC_ACQUIRE);
        if (put == get) {
            if (published_get != get) {
                __atomic_store_n(&h->get, get, __ATOMIC_RELEASE);
                __atomic_store_n(&h->done, last_serial, __ATOMIC_RELEASE);
                published_get = get;
                uint64_t wait = __atomic_load_n(&h->wait_serial, __ATOMIC_ACQUIRE);
                if (wait && wait <= last_serial &&
                    __atomic_compare_exchange_n(&h->wait_serial, &wait, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                    mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
            }
            if (busy_calls) {
                __atomic_store_n(&g_vk_busy, mime_now_ns(), __ATOMIC_RELAXED);
                busy_calls = 0;
            }
            if (__atomic_load_n(&c->closing, __ATOMIC_ACQUIRE))
                break;
            if (burst_calls >= 1u && spin_ns < 32000u)
                spin_ns = 32000u;
            if (spin_ns) {
                uint64_t until = mime_now_ns() + spin_ns;
                for (unsigned spin = 0; put == get; spin++) {
                    poll_mirrors(c);
                    if ((spin & 63u) == 63u && mime_now_ns() >= until)
                        break;
#if defined(__x86_64__)
                    __builtin_ia32_pause();
#else
                    __asm__ volatile("yield");
#endif
                    put = __atomic_load_n(&h->put, __ATOMIC_ACQUIRE);
                }
            }
            if (put != get) {
                if (spin_ns < 250000u) {
                    spin_ns += 64000u;
                    if (spin_ns > 250000u)
                        spin_ns = 250000u;
                }
            }
            else {
                spin_ns = burst_calls >= 2u ? spin_ns / 2u : 0u;
                burst_calls = 0;
                poll_mirrors(c);
                if (c->mirrors_pending)
                    arm_lazy_mirrors(c);
                __atomic_store_n(&h->host_idle, 1, __ATOMIC_SEQ_CST);
                put = __atomic_load_n(&h->put, __ATOMIC_SEQ_CST);
                if (put == get) {
                    while (!__atomic_load_n(&c->closing, __ATOMIC_ACQUIRE) && !mime_wake_wait(c->kick, 100) &&
                           __atomic_load_n(&h->put, __ATOMIC_SEQ_CST) == get) {
                    if (c->mirrors_pending)
                        break;
                }
                }
                __atomic_store_n(&h->host_idle, 0, __ATOMIC_SEQ_CST);
                continue;
            }
        }
        uint32_t at = (uint32_t)(get % MVK_RING_SIZE);
        if (MVK_RING_SIZE - at < sizeof(MvkCallHeader)) {
            /* too little room for a call at the end of the ring: the guest went on at its start. */
            get += MVK_RING_SIZE - at;
            continue;
        }
        MvkCallHeader header;
        memcpy(&header, c->ring + at, sizeof(header));
        if (header.size < sizeof(header) || (header.size & 7) || header.size > MVK_RING_SIZE - at ||
            get + header.size > put) {
            mime_warn("vulkan: connection %u lost: a call of %u bytes at %u", c->index, header.size, at);
            __atomic_store_n(&h->lost, 1, __ATOMIC_RELEASE);
            mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
            break;
        }
        if (header.op != MVK_OP_NOP) {
            memcpy(c->call, c->ring + at, header.size);
            MvkCall call = {.conn = c, .fn = &c->fn, .header = header};
            if (header.op == MVK_OP_RECORD && get + header.size < put) {
                uint64_t next_get = get + header.size;
                uint32_t next_at = (uint32_t)(next_get % MVK_RING_SIZE);
                if (MVK_RING_SIZE - next_at < sizeof(MvkCallHeader)) {
                    next_get += MVK_RING_SIZE - next_at;
                    next_at = 0;
                }
                if (next_get + sizeof(MvkCallHeader) <= put) {
                    MvkCallHeader next_hdr;
                    memcpy(&next_hdr, c->ring + next_at, sizeof(next_hdr));
                    if (next_hdr.op == MVK_OP_QUEUE_SUBMIT || next_hdr.op == MVK_OP_QUEUE_SUBMIT2)
                        call.submit_follows = true;
                    else if (next_hdr.op == MVK_OP_RECORD)
                        call.record_follows = true;
                }
            }
            if (header.reply != MVK_NO_REPLY &&
                (header.reply > MVK_REPLY_SIZE || header.reply_size > MVK_REPLY_SIZE - header.reply ||
                 header.reply_size < 16))
                call.header.reply = MVK_NO_REPLY;
            call.in = (MvkDecoder){c->call + sizeof(header), c->call + sizeof(header), c->call + header.size, 0, c,
                                   c->arena, 0, ARENA_SIZE};
            run_call(&call);
            if (__atomic_load_n(&h->lost, __ATOMIC_ACQUIRE)) {
                mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
                break;
            }
            trim_arena_tail(c->arena, call.in.arena_used);
            burst_calls++;
            last_serial = header.serial;
            if (++busy_calls >= 256u) {
                __atomic_store_n(&g_vk_busy, mime_now_ns(), __ATOMIC_RELAXED);
                busy_calls = 0;
            }
        }
        get += header.size;
        uint64_t wait = __atomic_load_n(&h->wait_serial, __ATOMIC_ACQUIRE);
        if (header.reply != MVK_NO_REPLY || get >= put || (burst_calls & 15u) == 0 ||
            (wait && wait <= last_serial)) {
            __atomic_store_n(&h->get, get, __ATOMIC_RELEASE);
            published_get = get;
            if (header.op != MVK_OP_NOP || wait) {
                __atomic_store_n(&h->done, last_serial, __ATOMIC_RELEASE);
                if (wait && wait <= last_serial &&
                    __atomic_compare_exchange_n(&h->wait_serial, &wait, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                    mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
            }
        }
    }
    return nullptr;
}

/* ------------------------------------------------------------------ hypercalls. */

/* ------------------------------------------------------------------ the host's own device. */

/*
 * OpenGL channels use a host-owned connection without a guest ring. its instance supports presenter surfaces;
 * the caller creates the required device.
 */
bool mvk_internal_instance(MvkConnection *c, uint32_t api)
{
    if (!MvkQueueSyncInit(c))
        return false;
    if (!load_library(c)) {
        MvkQueueSyncDestroy(c);
        return false;
    }
    PFN_vkEnumerateInstanceExtensionProperties enumerate =
        (PFN_vkEnumerateInstanceExtensionProperties)c->gipa(nullptr, "vkEnumerateInstanceExtensionProperties");
    uint32_t count = 0;
    enumerate(nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    if (!list) {
        MvkQueueSyncDestroy(c);
        return false;
    }
    enumerate(nullptr, &count, list);
    const char *names[12];
    uint32_t n = 0;
    for (const char *const *x = mvk_wsi_instance_extensions; *x && n < 8; x++)
        if (host_has(list, count, *x))
            names[n++] = *x;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "mime", 1, "mime", 1, api};
    VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, names};
    info.enabledLayerCount = 0;
    info.ppEnabledLayerNames = nullptr;
    info.enabledExtensionCount = n;
    free(list);
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)c->gipa(nullptr, "vkCreateInstance");
    if (!create || create(&info, nullptr, &c->instance) != VK_SUCCESS) {
        c->instance = VK_NULL_HANDLE;
        MvkQueueSyncDestroy(c);
        return false;
    }
    mvk_load_dispatch(&c->fn, c->gipa, c->instance, nullptr, nullptr);
    mvk_budget_hook(c, nullptr);
    pthread_mutex_init(&c->live_lock, nullptr);
    return true;
}

/* the device the caller made on the instance, with one queue of family. */
void mvk_internal_device(MvkConnection *c, VkPhysicalDevice physical, VkDevice device, uint32_t family)
{
    c->physical_device = physical;
    c->device = device;
    c->timelines = true;
    c->host_import = true;
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
    mvk_load_dispatch(&c->fn, c->gipa, c->instance, gdpa, device);
    mvk_budget_hook(c, nullptr);
    dump_hook(c);
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &host};
    c->fn.vkGetPhysicalDeviceProperties2(physical, &props);
    c->import_alignment = host.minImportedHostPointerAlignment ? host.minImportedHostPointerAlignment : 4096;
    VkQueue q = VK_NULL_HANDLE;
    c->fn.vkGetDeviceQueue(device, family, 0, &q);
    c->queues[0].queue = q;
    c->queues[0].family = family;
    c->queue_count = 1;
}

/* when the warm up of the driver began and ended, in the host's nanoseconds. */
static uint64_t g_warm_began, g_warm_done;

uint64_t mime_vk_open(MimeVm *vm, uint64_t pa, uint64_t size, uint64_t *index)
{
    if (size != MVK_CONNECTION_SIZE)
        return MIME_HC_STATUS_INVALID;
    uint8_t *base = mime_vm_phys(vm, pa, size);
    if (!base)
        return MIME_HC_STATUS_INVALID;
    MvkConnection *c = calloc(1, sizeof(*c));
    if (!c)
        return MIME_HC_STATUS_NO_MEMORY;
    if (!MvkQueueSyncInit(c)) {
        free(c);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    c->vm = vm;
    c->header = (MvkHeader *)base;
    c->ring = base + MVK_RING_OFFSET;
    c->reply = base + MVK_REPLY_OFFSET;
    c->call = malloc(MVK_MAX_CALL);
    c->arena = malloc(ARENA_SIZE);
    c->handle_chunks = calloc(CHUNKS, sizeof(uint64_t *));
    pthread_mutex_init(&c->job_lock, nullptr);
    pthread_cond_init(&c->job_done, nullptr);
    pthread_mutex_init(&c->watch_lock, nullptr);
    pthread_cond_init(&c->watch_cond, nullptr);
    pthread_cond_init(&c->watch_round, nullptr);
    pthread_mutex_init(&c->record_lock, nullptr);
    pthread_cond_init(&c->record_done, nullptr);
    pthread_mutex_init(&c->live_lock, nullptr);
    if (!c->call || !c->arena || !c->handle_chunks) {
        free(c->call);
        free(c->arena);
        free(c->handle_chunks);
        MvkQueueSyncDestroy(c);
        free(c);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    mime_info("vulkan: a connection opens %llu ms after the warm up began, which is %s",
              (unsigned long long)((mime_now_ns() - __atomic_load_n(&g_warm_began, __ATOMIC_ACQUIRE)) / 1000000), __atomic_load_n(&g_warm_done, __ATOMIC_ACQUIRE) ? "done" : "not done");
    pthread_mutex_lock(&g_lock);
    uint32_t i = 1;
    while (i < MAX_CONNECTIONS && g_connections[i])
        i++;
    c->kick = i < MAX_CONNECTIONS ? mime_wake_create(vm, i) : nullptr;
    if (!c->kick) {
        pthread_mutex_unlock(&g_lock);
        free(c->call);
        free(c->arena);
        free(c->handle_chunks);
        MvkQueueSyncDestroy(c);
        free(c);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    c->index = i;
    c->profile = MhpCreate();
    if (c->profile) {
        MhpCount(c->profile, "queue_sync_per_queue", c->queue_sync && c->queue_sync->per_queue);
        c->mirror_profile = calloc(1, sizeof(*c->mirror_profile));
        if (c->mirror_profile && pthread_mutex_init(&c->mirror_profile->lock, nullptr)) {
            free(c->mirror_profile);
            c->mirror_profile = nullptr;
        }
        if (!c->mirror_profile)
            MhpCount(c->profile, "mirror_profile_alloc_failed", 1);
    }
    g_connections[i] = c;
    pthread_mutex_unlock(&g_lock);
    pthread_create(&c->thread, nullptr, connection_main, c);
    *index = i;
    return MIME_HC_STATUS_OK;
}

void mime_vk_kick(uint64_t index)
{
    pthread_mutex_lock(&g_lock);
    MvkConnection *c = index < MAX_CONNECTIONS ? g_connections[index] : nullptr;
    if (c && !__atomic_load_n(&c->closing, __ATOMIC_ACQUIRE))
        mime_wake_signal(c->kick);
    pthread_mutex_unlock(&g_lock);
}

static pthread_mutex_t g_teardown_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * returns once the calls every guest process posted before it have run and the presents among them are shown or kept.
 * the host runs a connection's calls and its presents after the guest went on, so a read of what a window presented
 * would give the frame before the last one. the window manager of Windows syncs the same way for a capture of the pixels
 * of a window, with DwmSyncCaptureSurfaceBits. a connection that does not catch up in a short while is left alone.
 */
void mime_vk_sync(void)
{
    MvkConnection *list[MAX_CONNECTIONS];
    uint64_t put[MAX_CONNECTIONS];
    uint32_t count = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 1; i < MAX_CONNECTIONS; i++) {
        MvkConnection *c = g_connections[i];
        if (!c || !c->header || __atomic_load_n(&c->closing, __ATOMIC_ACQUIRE))
            continue;
        __atomic_add_fetch(&c->syncing, 1, __ATOMIC_ACQ_REL);
        list[count] = c;
        put[count++] = __atomic_load_n(&c->header->put, __ATOMIC_ACQUIRE);
    }
    pthread_mutex_unlock(&g_lock);
    uint64_t until = mime_now_ns() + 500000000;
    for (uint32_t i = 0; i < count; i++) {
        MvkConnection *c = list[i];
        MvkHeader *h = c->header;
        if (__atomic_load_n(&h->get, __ATOMIC_ACQUIRE) < put[i])
            mime_wake_signal(c->kick);
        while (__atomic_load_n(&h->get, __ATOMIC_ACQUIRE) < put[i] && !__atomic_load_n(&c->closing, __ATOMIC_ACQUIRE) &&
               !__atomic_load_n(&h->lost, __ATOMIC_ACQUIRE) && mime_now_ns() < until) {
            struct timespec pause = {0, 100000};
            nanosleep(&pause, nullptr);
        }
        mvk_wsi_drain_until(c, until);
        __atomic_sub_fetch(&c->syncing, 1, __ATOMIC_ACQ_REL);
    }
}

void mime_gpu_teardown_enter(void)
{
    pthread_mutex_lock(&g_teardown_lock);
}

void mime_gpu_teardown_leave(void)
{
    pthread_mutex_unlock(&g_teardown_lock);
}

/* returns once the host and the GPU no longer use the connection's memory, as the guest frees it next. */
void mime_vk_close(uint64_t index)
{
    pthread_mutex_lock(&g_lock);
    MvkConnection *c = index < MAX_CONNECTIONS ? g_connections[index] : nullptr;
    if (c && !__atomic_load_n(&c->closing, __ATOMIC_ACQUIRE))
        __atomic_store_n(&c->closing, true, __ATOMIC_RELEASE);
    else
        c = nullptr;
    pthread_mutex_unlock(&g_lock);
    if (!c)
        return;
    mime_wake_signal(c->kick);
    /* a read of a window that sync waits for the connection is done with it first. */
    while (__atomic_load_n(&c->syncing, __ATOMIC_ACQUIRE)) {
        struct timespec pause = {0, 100000};
        nanosleep(&pause, nullptr);
    }
    pthread_join(c->thread, nullptr);
    drain_records(c);
    /* ensure any recorder worker that just hit records_pending == 0 has unlocked record_lock before freeing c. */
    pthread_mutex_lock(&c->record_lock);
    pthread_mutex_unlock(&c->record_lock);
    record_free_pool(c);
    drain_jobs(c);
    mvk_wsi_close(c);
    if (c->device)
        stop_watcher(c);
    if (c->device) {
        MvkDeviceGuard idle = MvkDeviceEnter(c);
        c->fn.vkDeviceWaitIdle(c->device);
        MvkDeviceLeave(&idle);
        mvk_d12pipe_close(c);
        mvk_video_close(c);
        /* Quarantine keeps this closing connection, its driver and the
         * backing alive. The VM has already been asked to stop. */
        if (!destroy_leftovers(c))
            return;
        mime_gpu_teardown_enter();
        mvk_budget_forget(c->device);
        mime_import_buffer_forget(c->device);
        MvkDeviceGuard destroy = MvkDeviceEnter(c);
        c->fn.vkDestroyDevice(c->device, nullptr);
        MvkDeviceLeave(&destroy);
        mime_gpu_teardown_leave();
    }
#ifdef __linux__
    mvk_vram_close(c);
#endif
    free(c->live);
    if (c->host_instance)
        instance_release(c->host_instance);
    if (c->library)
        dlclose(c->library);
    free(c->watches);
    free(c->buffer_pools);
    shader_cache_close(c);
    for (uint32_t i = 0; i < CHUNKS && c->handle_chunks; i++)
        free(c->handle_chunks[i]);
    free(c->handle_chunks);
    free(c->reverse);
    free(c->call);
    free(c->arena);
    /* A new connection must not reuse the PIO datamatch while it still targets this eventfd. */
    pthread_mutex_lock(&g_lock);
    free(c->record_scratch);
    mime_wake_destroy(c->vm, c->kick);
    g_connections[index] = nullptr;
    pthread_mutex_unlock(&g_lock);
    if (c->mirror_profile) {
        pthread_mutex_destroy(&c->mirror_profile->lock);
        free(c->mirror_profile);
    }
    MhpDestroy(c->profile, c->index);
    MvkQueueSyncDestroy(c);
    free(c);
}

static void warm_wait(void);

/* ------------------------------------------------------------------ the gpus the machine reports */

#define GPU_LIST_NAME "gpus"
#define GPU_LIST_HEADER "mime gpus 1"

static int gpu_rank(VkPhysicalDeviceType type)
{
    return type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 0 : type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 2;
}

/* dxgi's adapters: no cpu drivers nor ones below vulkan 1.3, discrete ones first, vulkan's order within a kind. */
static uint32_t gpu_list(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, MimeBootGpu *gpus,
                         VkPhysicalDevice *physical, uint32_t max)
{
    PFN_vkEnumeratePhysicalDevices enumerate =
        (PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties properties =
        (PFN_vkGetPhysicalDeviceProperties)gipa(instance, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties memory =
        (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(instance, "vkGetPhysicalDeviceMemoryProperties");
    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES];
    uint32_t count = MAX_PHYSICAL_DEVICES, n = 0;
    int ranks[MIME_BOOT_GPUS];
    if (!enumerate || !properties || !memory || enumerate(instance, &count, devices) < 0)
        return 0;
    for (uint32_t i = 0; i < count && n < max; i++) {
        VkPhysicalDeviceProperties p;
        properties(devices[i], &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || p.apiVersion < VK_API_VERSION_1_3)
            continue;
        MimeBootGpu gpu = {};
        mime_strlcpy(gpu.name, p.deviceName, sizeof(gpu.name));
        gpu.vendor = p.vendorID;
        gpu.device = p.deviceID;
        gpu.driver_version = p.driverVersion;
        gpu.integrated = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        /* like dxgi's adapters, where an integrated gpu's memory is shared system memory. */
        VkPhysicalDeviceMemoryProperties m;
        memory(devices[i], &m);
        for (uint32_t h = 0; h < m.memoryHeapCount; h++)
            if (m.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                gpu.memory += m.memoryHeaps[h].size;
        if (gpu.integrated)
            gpu.memory = 128ull << 20;
        int rank = gpu_rank(p.deviceType);
        uint32_t at = n++;
        while (at && ranks[at - 1] > rank) {
            gpus[at] = gpus[at - 1];
            if (physical)
                physical[at] = physical[at - 1];
            ranks[at] = ranks[at - 1];
            at--;
        }
        gpus[at] = gpu;
        if (physical)
            physical[at] = devices[i];
        ranks[at] = rank;
    }
    return n;
}

static bool boot_gpu_matches(MvkConnection *c, uint32_t index, const MimeBootGpu *live)
{
    if (index >= c->vm->boot->gpu_count)
        return false;
    const MimeBootGpu *boot = &c->vm->boot->gpus[index];
    return live->vendor == boot->vendor && live->device == boot->device &&
           live->driver_version == boot->driver_version && !strncmp(live->name, boot->name, sizeof(boot->name));
}

/* Apply the boot ranking to the handles of the same Vulkan instance. */
VkPhysicalDevice mvk_boot_physical(MvkConnection *c, uint32_t index)
{
    MimeBootGpu gpus[MIME_BOOT_GPUS];
    VkPhysicalDevice physical[MIME_BOOT_GPUS];
    if (index >= MIME_BOOT_GPUS || index >= c->vm->boot->gpu_count ||
        index >= gpu_list(c->gipa, c->instance, gpus, physical, MIME_BOOT_GPUS))
        return VK_NULL_HANDLE;
    return boot_gpu_matches(c, index, &gpus[index]) ? physical[index] : VK_NULL_HANDLE;
}

static void gpu_list_path(const MimePaths *paths, char *out, size_t size)
{
    snprintf(out, size, "%s/%s", paths ? paths->cache : "", GPU_LIST_NAME);
}

static void gpu_list_save(const MimePaths *paths, const MimeBootGpu *gpus, uint32_t count)
{
    char path[MIME_PATH_MAX], part[MIME_PATH_MAX + 16];
    gpu_list_path(paths, path, sizeof(path));
    snprintf(part, sizeof(part), "%s.%d", path, (int)getpid());
    FILE *f = fopen(part, "w");
    if (!f)
        return;
    fprintf(f, "%s\n", GPU_LIST_HEADER);
    for (uint32_t i = 0; i < count; i++)
        fprintf(f, "%x %x %x %u %llu %s\n", gpus[i].vendor, gpus[i].device, gpus[i].driver_version,
                gpus[i].integrated, (unsigned long long)gpus[i].memory, gpus[i].name);
    if (fclose(f) != 0 || rename(part, path) != 0)
        unlink(part);
}

static bool gpu_list_load(const MimePaths *paths, MimeBootGpu *gpus, uint32_t max, uint32_t *count)
{
    char path[MIME_PATH_MAX], line[512];
    gpu_list_path(paths, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool valid = fgets(line, sizeof(line), f) && !strncmp(line, GPU_LIST_HEADER, strlen(GPU_LIST_HEADER));
    *count = 0;
    while (valid && *count < max && fgets(line, sizeof(line), f)) {
        MimeBootGpu gpu = {};
        unsigned long long memory;
        int name_at = 0;
        if (sscanf(line, "%x %x %x %u %llu %n", &gpu.vendor, &gpu.device, &gpu.driver_version, &gpu.integrated,
                   &memory, &name_at) < 5 || !name_at)
            continue;
        line[strcspn(line, "\n")] = 0;
        mime_strlcpy(gpu.name, line + name_at, sizeof(gpu.name));
        gpu.memory = memory;
        gpus[(*count)++] = gpu;
    }
    fclose(f);
    return valid;
}

/*
 * the gpus as the last start found them, kept so a boot does not wait for the driver; the warm up refreshes the list
 * for the next one. only the first start asks vulkan before the guest boots, and a start after one that found no gpu:
 * a driver that failed once, as between an update of its libraries and the reboot, would cost one more boot without it.
 */
uint32_t mime_vk_gpus(const MimePaths *paths, MimeBootGpu *gpus, uint32_t max)
{
    uint32_t count = 0;
    if (gpu_list_load(paths, gpus, max, &count) && count)
        return count;
    count = 0;
    MvkConnection probe = {};
    if (!load_library(&probe))
        return 0;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)probe.gipa(nullptr, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "mime", 1, "mime", 1, VK_API_VERSION_1_1};
    VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
    VkInstance instance;
    if (!create || create(&info, nullptr, &instance) != VK_SUCCESS)
        return 0;
    count = gpu_list(probe.gipa, instance, gpus, nullptr, max);
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)probe.gipa(instance, "vkDestroyInstance");
    if (destroy)
        destroy(instance, nullptr);
    gpu_list_save(paths, gpus, count);
    return count;
}

void mime_vk_close_all(void)
{
    mime_kmt_close_all();
    warm_wait();
    /* save requests even if shutdown precedes the background write. */
    learned_save();
    for (uint64_t i = 0; i < MAX_CONNECTIONS; i++)
        mime_vk_close(i);
    pool_release();
}

/*
 * load the Vulkan loader and driver during boot, taking 120 ms, then query importable memory through a
 * temporary device, taking 70 ms. retain an instance so closing the last guest connection does not unload the
 * driver.
 */
static void *warm_run(void)
{
    uint64_t began = mime_now_ns();
    __atomic_store_n(&g_warm_began, began, __ATOMIC_RELEASE);
    MvkConnection warm = {};
    if (!mvk_internal_instance(&warm, VK_API_VERSION_1_1))
        return nullptr;
    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES];
    uint32_t count = MAX_PHYSICAL_DEVICES;
    if (warm.fn.vkEnumeratePhysicalDevices(warm.instance, &count, devices) >= 0)
        for (uint32_t i = 0; i < count; i++)
            importable_types(&warm, devices[i]);
    MimeBootGpu gpus[MIME_BOOT_GPUS];
    gpu_list_save(mime_daemon_paths(), gpus, gpu_list(warm.gipa, warm.instance, gpus, nullptr, MIME_BOOT_GPUS));
    /* retain the instance to keep the driver loaded. */
    uint64_t done = mime_now_ns();
    __atomic_store_n(&g_warm_done, done, __ATOMIC_RELEASE);
    mime_info("vulkan: the driver is warm after %llu ms", (unsigned long long)((done - began) / 1000000));
    /* prepare the last run's device after driver loading and replenish it after use. */
    if (getenv("MIME_VK_SPARE_QUIET_MS"))
        g_quiet_ns = strtoull(getenv("MIME_VK_SPARE_QUIET_MS"), nullptr, 10) * 1000000ull;
    if (getenv("MIME_VK_NO_SPARE")) {
        /* disable device reuse to isolate device-specific problems. */
        g_no_spare = true;
        g_maker_stop = true;
    } else {
        learned_load();
        maker_request(0, false);
    }
    for (;;) {
        pthread_mutex_lock(&g_maker_lock);
        /* a minute at most without a request, to give back the devices nobody took. */
        uint64_t idle_until = realtime_ns() + 60000000000ull;
        while (!g_maker_stop && !g_maker_at && realtime_ns() < idle_until) {
            struct timespec until = {(time_t)(idle_until / 1000000000ull), (long)(idle_until % 1000000000ull)};
            pthread_cond_timedwait(&g_maker_wake, &g_maker_lock, &until);
        }
        while (!g_maker_stop && g_maker_at > realtime_ns()) {
            struct timespec until = {(time_t)(g_maker_at / 1000000000ull), (long)(g_maker_at % 1000000000ull)};
            pthread_cond_timedwait(&g_maker_wake, &g_maker_lock, &until);
        }
        bool stop = g_maker_stop, fill = g_maker_at != 0, quiet = g_maker_quiet;
        g_maker_at = 0;
        g_maker_quiet = false;
        pthread_mutex_unlock(&g_maker_lock);
        if (stop)
            break;
        if (fill) {
            learned_save();
            if (quiet && mime_now_ns() - __atomic_load_n(&g_vk_busy, __ATOMIC_RELAXED) < g_quiet_ns) {
                /* the guest is calling the driver: asked again in a second. */
                maker_request(1000000000ull, true);
            }
            else {
                spare_fill(quiet);
                /* a second device is for the next program, and made when no program is starting. */
                if (!quiet)
                    maker_request(REFILL_DELAY_NS, true);
            }
        }
        spare_expire();
    }
    MvkQueueSyncDestroy(&warm);
    return nullptr;
}

static pthread_t g_warm_thread;
static bool g_warm_started;
/* the warm up thread ended, for a join with a time limit. */
static pthread_mutex_t g_warm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_warm_ended_cond = PTHREAD_COND_INITIALIZER;
static bool g_warm_ended;

static void *warm_main(void *arg)
{
    mime_set_thread_name("mime-vk-warm");
    warm_run();
    pthread_mutex_lock(&g_warm_lock);
    g_warm_ended = true;
    pthread_cond_broadcast(&g_warm_ended_cond);
    pthread_mutex_unlock(&g_warm_lock);
    return nullptr;
}

void mime_vk_warm_up(void)
{
    g_warm_started = pthread_create(&g_warm_thread, nullptr, warm_main, nullptr) == 0;
}

/*
 * shutdown may begin while the warmup thread is inside the driver. join it before closing anything, since
 * exiting during driver work can crash its destructors.
 */
static void warm_wait(void)
{
    if (!g_warm_started)
        return;
    g_warm_started = false;
    pthread_mutex_lock(&g_maker_lock);
    g_maker_stop = true;
    pthread_cond_signal(&g_maker_wake);
    pthread_mutex_unlock(&g_maker_lock);
    /* a driver that hangs must not hang the machine's end. */
    struct timespec limit;
    clock_gettime(CLOCK_REALTIME, &limit);
    limit.tv_sec += 3;
    pthread_mutex_lock(&g_warm_lock);
    while (!g_warm_ended && pthread_cond_timedwait(&g_warm_ended_cond, &g_warm_lock, &limit) == 0) {
    }
    bool ended = g_warm_ended;
    pthread_mutex_unlock(&g_warm_lock);
    if (ended) {
        pthread_join(g_warm_thread, nullptr);
    } else {
        pthread_detach(g_warm_thread);
        mime_warn("vulkan: the warm up of the driver did not end in time");
    }
}
