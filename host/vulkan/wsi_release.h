/* CPU acknowledgement of a binary release *submission*, not GPU release.
 * The acquire still submits a GPU wait for the binary semaphore. A ticket is
 * per image reuse; finishing an older present job never touches a new ticket.
 * Do not hold this lock while taking a queue, presenter, or WSI job lock. */
#ifndef MIME_WSI_RELEASE_H
#define MIME_WSI_RELEASE_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef enum MvkReleasePhase {
    MVK_RELEASE_NONE,
    MVK_RELEASE_WAITING,
    MVK_RELEASE_ACCEPTED,
    MVK_RELEASE_FAILED,
} MvkReleasePhase;

typedef struct MvkReleaseSlot {
    uint64_t ticket;
    MvkReleasePhase phase;
} MvkReleaseSlot;

typedef struct MvkReleaseSync {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    bool failed;
} MvkReleaseSync;

static inline MvkReleaseSync *MvkReleaseCreate(void)
{
    MvkReleaseSync *r = calloc(1, sizeof(*r));
    if (r) {
        if (!pthread_mutex_init(&r->lock, nullptr)) {
            if (!pthread_cond_init(&r->changed, nullptr))
                return r;
            pthread_mutex_destroy(&r->lock);
        }
        free(r);
    }
    return nullptr;
}

static inline void MvkReleaseDestroy(MvkReleaseSync *r)
{
    if (!r)
        return;
    pthread_cond_destroy(&r->changed);
    pthread_mutex_destroy(&r->lock);
    free(r);
}

static inline bool MvkReleaseFailed(const MvkReleaseSync *r)
{
    return r && __atomic_load_n(&r->failed, __ATOMIC_ACQUIRE);
}

static inline void MvkReleaseAbort(MvkReleaseSync *r)
{
    pthread_mutex_lock(&r->lock);
    __atomic_store_n(&r->failed, true, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&r->changed);
    pthread_mutex_unlock(&r->lock);
}

static inline uint64_t MvkReleaseBegin(MvkReleaseSync *r, MvkReleaseSlot *slot)
{
    uint64_t ticket = 0;
    pthread_mutex_lock(&r->lock);
    if (!MvkReleaseFailed(r) && slot->phase == MVK_RELEASE_NONE) {
        if (!++slot->ticket)
            ++slot->ticket;
        ticket = slot->ticket;
        slot->phase = MVK_RELEASE_WAITING;
    }
    pthread_mutex_unlock(&r->lock);
    return ticket;
}

static inline bool MvkReleaseAccepted(MvkReleaseSync *r, MvkReleaseSlot *slot, uint64_t ticket)
{
    pthread_mutex_lock(&r->lock);
    bool ok = !MvkReleaseFailed(r) && ticket && slot->ticket == ticket && slot->phase == MVK_RELEASE_WAITING;
    if (ok) {
        slot->phase = MVK_RELEASE_ACCEPTED;
        pthread_cond_broadcast(&r->changed);
    }
    pthread_mutex_unlock(&r->lock);
    return ok;
}

static inline MvkReleasePhase MvkReleaseAwait(MvkReleaseSync *r, MvkReleaseSlot *slot, uint64_t *ticket)
{
    pthread_mutex_lock(&r->lock);
    while (!MvkReleaseFailed(r) && slot->phase == MVK_RELEASE_WAITING)
        pthread_cond_wait(&r->changed, &r->lock);
    MvkReleasePhase phase = MvkReleaseFailed(r) ? MVK_RELEASE_FAILED : slot->phase;
    *ticket = phase == MVK_RELEASE_ACCEPTED ? slot->ticket : 0;
    pthread_mutex_unlock(&r->lock);
    return phase;
}

/* Only the wire thread consumes, and only after its own wait was submitted. */
static inline bool MvkReleaseConsume(MvkReleaseSync *r, MvkReleaseSlot *slot, uint64_t ticket)
{
    pthread_mutex_lock(&r->lock);
    bool ok = !MvkReleaseFailed(r) && ticket && slot->ticket == ticket && slot->phase == MVK_RELEASE_ACCEPTED;
    if (ok)
        slot->phase = MVK_RELEASE_NONE;
    pthread_mutex_unlock(&r->lock);
    return ok;
}

#endif
