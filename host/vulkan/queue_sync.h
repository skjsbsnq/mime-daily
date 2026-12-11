/* Vulkan requires external synchronization per actual VkQueue. A shared device
 * gate excludes every queue during device-wide waits/destruction. The optional
 * host-only FIFO queue has an exact-handle lock, disjoint from both legacy and
 * hashed app locks. FIFO handles are published before WSI starts and cleared
 * after it closes; they are never rebound while there are users.
 * Lock order: device gate (read) -> queue mutex, or device gate (write) alone.
 * Guards must never be nested or upgraded. The mode is fixed at initialization.
 */
#ifndef MIME_VK_QUEUE_SYNC_H
#define MIME_VK_QUEUE_SYNC_H

#include "mvk_host.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MVK_QUEUE_LOCKS 64u

typedef struct MvkQueueSync {
    pthread_rwlock_t device_gate;
    pthread_mutex_t queues[MVK_QUEUE_LOCKS];
    bool per_queue;
    bool fifo_enabled;
    bool overlap_enabled;
    bool present_lock_ready;
    VkQueue present_queue;
    VkQueue d12_present_queue;
    pthread_mutex_t present_lock;
    VkQueue fifo_queue;
    pthread_mutex_t fifo_lock;
} MvkQueueSync;

typedef struct MvkQueueGuard {
    MvkConnection *connection;
    pthread_mutex_t *mutex;
    bool gate;
} MvkQueueGuard;
typedef MvkQueueGuard MvkDeviceGuard;

static inline unsigned MvkQueueLockIndex(VkQueue queue)
{
    uint64_t value = (uint64_t)(uintptr_t)queue;
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdull;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ull;
    value ^= value >> 33;
    return (unsigned)value & (MVK_QUEUE_LOCKS - 1);
}

/* An allocation/extra-lock failure retains the original connection mutex. */
static inline bool MvkQueueSyncInit(MvkConnection *c)
{
    if (c->queue_sync_initialized)
        return true;
    if (pthread_mutex_init(&c->queue_lock, nullptr))
        return false;
    c->queue_sync_initialized = true;
    MvkQueueSync *s = calloc(1, sizeof(*s));
    if (!s)
        return true;
    if (pthread_rwlock_init(&s->device_gate, nullptr)) {
        free(s);
        return true;
    }
    unsigned initialized = 0;
    while (initialized < MVK_QUEUE_LOCKS && !pthread_mutex_init(&s->queues[initialized], nullptr))
        initialized++;
    if (initialized != MVK_QUEUE_LOCKS) {
        while (initialized)
            pthread_mutex_destroy(&s->queues[--initialized]);
        pthread_rwlock_destroy(&s->device_gate);
        free(s);
        return true;
    }
    const char *mode = getenv("MIME_VK_QUEUE_SYNC");
    /* Keep the global lock as the daily default. Per-queue locking is opt-in. */
    s->per_queue = mode && !strcmp(mode, "1");
#ifdef __linux__
    const char *fifo = getenv("MIME_VK_D3D11_FIFO_QUEUE");
    s->fifo_enabled = (!fifo || !strcmp(fifo, "1")) && !pthread_mutex_init(&s->fifo_lock, nullptr);
    const char *early = getenv("MIME_VK_D3D11_EARLY_ACQUIRE");
    const char *overlap = getenv("MIME_VK_D3D11_FIFO_OVERLAP");
    s->present_lock_ready = !pthread_mutex_init(&s->present_lock, nullptr);
    s->overlap_enabled = s->fifo_enabled && (!early || !strcmp(early, "1")) &&
                         (!overlap || !strcmp(overlap, "1")) && s->present_lock_ready;
#endif
    c->queue_sync = s;
    return true;
}

/* All users must have stopped before locks are destroyed. */
static inline void MvkQueueSyncDestroy(MvkConnection *c)
{
    if (!c->queue_sync_initialized)
        return;
    MvkQueueSync *s = c->queue_sync;
    if (s) {
        if (s->present_lock_ready)
            pthread_mutex_destroy(&s->present_lock);
        if (s->fifo_enabled)
            pthread_mutex_destroy(&s->fifo_lock);
        for (unsigned i = 0; i < MVK_QUEUE_LOCKS; i++)
            pthread_mutex_destroy(&s->queues[i]);
        pthread_rwlock_destroy(&s->device_gate);
        free(s);
        c->queue_sync = nullptr;
    }
    pthread_mutex_destroy(&c->queue_lock);
    c->queue_sync_initialized = false;
}

static inline VkQueue MvkFifoQueue(const MvkConnection *c)
{
    return c->queue_sync ? c->queue_sync->fifo_queue : VK_NULL_HANDLE;
}

static inline pthread_mutex_t *MvkQueueMutex(MvkConnection *c, VkQueue queue)
{
    MvkQueueSync *s = c->queue_sync;
    if (s && queue && (queue == s->present_queue || queue == s->d12_present_queue))
        return &s->present_lock;
    if (s && queue && queue == s->fifo_queue)
        return &s->fifo_lock;
    return s && s->per_queue ? &s->queues[MvkQueueLockIndex(queue)] : &c->queue_lock;
}

static inline MvkQueueGuard MvkQueueEnter(MvkConnection *c, VkQueue queue)
{
    MvkQueueGuard guard = {.connection = c};
    if (c->queue_sync) {
        pthread_rwlock_rdlock(&c->queue_sync->device_gate);
        guard.gate = true;
    }
    guard.mutex = MvkQueueMutex(c, queue);
    pthread_mutex_lock(guard.mutex);
    return guard;
}

static inline void MvkQueueLeave(MvkQueueGuard *guard)
{
    if (guard->mutex)
        pthread_mutex_unlock(guard->mutex);
    if (guard->gate)
        pthread_rwlock_unlock(&guard->connection->queue_sync->device_gate);
    *guard = (MvkQueueGuard){};
}

static inline MvkDeviceGuard MvkDeviceEnter(MvkConnection *c)
{
    MvkDeviceGuard guard = {.connection = c};
    if (c->queue_sync) {
        pthread_rwlock_wrlock(&c->queue_sync->device_gate);
        guard.gate = true;
    } else {
        guard.mutex = &c->queue_lock;
        pthread_mutex_lock(guard.mutex);
    }
    return guard;
}

static inline void MvkDeviceLeave(MvkDeviceGuard *guard) { MvkQueueLeave(guard); }

static inline bool MvkQueueRetryBefore(int status, uint64_t deadline)
{
    if (status != EBUSY && status != EAGAIN)
        return false;
    uint64_t now = mime_now_ns();
    if (now >= deadline)
        return false;
    uint64_t left = deadline - now;
    const struct timespec pause = {0, (long)(left < 100000 ? left : 100000)};
    nanosleep(&pause, nullptr);
    return true;
}

/* Both acquisition stages share one absolute monotonic deadline. On failure no
 * lock remains held; a timed-out capture follows its existing cleanup path. */
static inline bool MvkQueueTryUntil(MvkConnection *c, VkQueue queue, uint64_t deadline, MvkQueueGuard *guard)
{
    *guard = (MvkQueueGuard){.connection = c};
    if (c->queue_sync) {
        for (;;) {
            if (mime_now_ns() >= deadline) {
                MvkQueueLeave(guard);
                return false;
            }
            int status = pthread_rwlock_tryrdlock(&c->queue_sync->device_gate);
            if (!status)
                break;
            if (!MvkQueueRetryBefore(status, deadline)) {
                MvkQueueLeave(guard);
                return false;
            }
        }
        guard->gate = true;
    }
    pthread_mutex_t *mutex = MvkQueueMutex(c, queue);
    for (;;) {
        if (mime_now_ns() >= deadline)
            break;
        int status = pthread_mutex_trylock(mutex);
        if (!status) {
            guard->mutex = mutex;
            return true;
        }
        if (!MvkQueueRetryBefore(status, deadline))
            break;
    }
    MvkQueueLeave(guard);
    return false;
}

#endif
