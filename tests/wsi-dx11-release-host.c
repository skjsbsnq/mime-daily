/* Test submission acknowledgement separately from native job completion. */
#include "../host/vulkan/wsi_release.h"
#include <assert.h>
#include <stdio.h>

typedef struct TicketCase {
    MvkReleaseSync *sync;
    MvkReleaseSlot slot;
    uint64_t ticket;
    pthread_barrier_t gate;
    MvkReleasePhase observed;
    uint64_t observed_ticket;
    unsigned jobs;
} TicketCase;

static void *acquire_thread(void *arg)
{
    TicketCase *c = arg;
    pthread_barrier_wait(&c->gate);
    c->observed = MvkReleaseAwait(c->sync, &c->slot, &c->observed_ticket);
    return nullptr;
}

static void start_wait(TicketCase *test, pthread_t *t)
{
    test->ticket = MvkReleaseBegin(test->sync, &test->slot);
    assert(test->ticket && !MvkReleaseBegin(test->sync, &test->slot));
    test->jobs++;
    assert(!pthread_barrier_init(&test->gate, nullptr, 2));
    assert(!pthread_create(t, nullptr, acquire_thread, test));
    pthread_barrier_wait(&test->gate);
}

static void finish_wait(TicketCase *test, pthread_t t)
{
    assert(!pthread_join(t, nullptr));
    pthread_barrier_destroy(&test->gate);
}

int main(void)
{
    MvkReleaseSync *s = MvkReleaseCreate();
    assert(s && !MvkReleaseFailed(s));
    TicketCase c = {.sync = s};
    uint64_t ticket = 42;
    assert(MvkReleaseAwait(s, &c.slot, &ticket) == MVK_RELEASE_NONE && !ticket);
    for (unsigned i = 0; i < 128; i++) {
        pthread_t t;
        start_wait(&c, &t);
        const uint64_t old = c.ticket;
        /* No consumption before successful copy or release-only submission. */
        assert(!MvkReleaseConsume(s, &c.slot, old));
        assert(MvkReleaseAccepted(s, &c.slot, old));
        finish_wait(&c, t);
        assert(c.observed == MVK_RELEASE_ACCEPTED && c.observed_ticket == old && c.jobs == 1);
        /* Now the app submits a GPU wait. The FIFO job has NOT returned. */
        assert(MvkReleaseConsume(s, &c.slot, old));
        assert(!MvkReleaseConsume(s, &c.slot, old));
        start_wait(&c, &t);
        assert(c.ticket != old && c.jobs == 2);
        /* Old present completion must not publish or consume the new ticket. */
        c.jobs--;
        assert(!MvkReleaseAccepted(s, &c.slot, old));
        assert(!MvkReleaseConsume(s, &c.slot, old));
        assert(MvkReleaseAccepted(s, &c.slot, c.ticket));
        finish_wait(&c, t);
        assert(c.observed == MVK_RELEASE_ACCEPTED && c.observed_ticket == c.ticket);
        assert(MvkReleaseConsume(s, &c.slot, c.ticket));
        c.jobs--;
    }
    /* A failed submit/device loss wakes different images; neither gets a
     * fabricated GPU signal. Keep the jobs accounted for through teardown. */
    TicketCase other = {.sync = s};
    pthread_t t1, t2;
    start_wait(&c, &t1);
    start_wait(&other, &t2);
    MvkReleaseAbort(s);
    finish_wait(&c, t1);
    finish_wait(&other, t2);
    assert(MvkReleaseFailed(s) && c.jobs == 1 && other.jobs == 1);
    assert(c.observed == MVK_RELEASE_FAILED && !c.observed_ticket);
    assert(other.observed == MVK_RELEASE_FAILED && !other.observed_ticket);
    assert(!MvkReleaseAccepted(s, &c.slot, c.ticket));
    assert(!MvkReleaseConsume(s, &c.slot, c.ticket));
    c.jobs--;
    other.jobs--;
    MvkReleaseDestroy(s);
    /* Recreate: no ticket or failure leaks from an earlier generation. */
    s = MvkReleaseCreate();
    MvkReleaseSlot new_chain = {};
    assert(s && MvkReleaseAwait(s, &new_chain, &ticket) == MVK_RELEASE_NONE && !ticket);
    MvkReleaseDestroy(s);
    puts("DX11 FIFO release submission, independent job lifetime, reuse and abort PASS");
    return 0;
}
