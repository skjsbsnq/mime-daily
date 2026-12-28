/* Host-only contract test. Includes the actual production decision and release
 * submission, with driver calls mocked; link with --gc-sections. This does not
 * model a window system or claim GPU completion from a successful submit. */
#include "../../host/vulkan/vkwsi.c"
#include <assert.h>
#include <stdio.h>

static MvkConnection connection;
static MvkWsi wsi;
static Presenter presenter;
static Swapchain chain, other;
static PresentJob old_job, new_job;
static MimeUiFrame frame;
static Waits waits;
static uint64_t counter;
static VkResult query_result, submit_result;
static unsigned submissions, queries, checks;
static bool signal_submitted;

uint64_t mime_now_ns(void) { return 1000; }

/* These jobs carry no early-acquire ticket. A failed release must leave
 * fallback possible without reporting device loss or waking the VM. */
void mime_log(MimeLogLevel level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
    assert(!"unexpected presentation transport error");
}

void mime_vm_raise_irq(MimeVm *vm, uint32_t bits)
{
    (void)vm;
    (void)bits;
    assert(!"unexpected guest interrupt");
}

void mime_wake_signal(MimeWake *wake)
{
    (void)wake;
    assert(!"unexpected guest wake");
}

static VkResult VKAPI_CALL counter_value(VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
    assert(semaphore == wsi.ready);
    assert(pthread_mutex_trylock(&wsi.lock) == EBUSY);
    queries++;
    *value = counter;
    return query_result;
}

static VkResult VKAPI_CALL submit(VkQueue queue, uint32_t count, const VkSubmitInfo *info, VkFence fence)
{
    assert(queue == old_job.queue && count == 1 && !fence);
    assert(pthread_mutex_trylock(&wsi.lock) == EBUSY);
    assert(pthread_mutex_trylock(&connection.queue_lock) == EBUSY);
    assert(chain.queued[0] == 1 && !signal_submitted);
    assert(info->commandBufferCount == 0 && info->waitSemaphoreCount == 1);
    assert(info->pWaitSemaphores[0] == wsi.ready && info->signalSemaphoreCount == 1);
    assert(info->pSignalSemaphores[0] == chain.released[0]);
    const VkTimelineSemaphoreSubmitInfo *values = info->pNext;
    assert(values && values->pWaitSemaphoreValues[0] == old_job.ready);
    submissions++;
    if (submit_result == VK_SUCCESS) signal_submitted = true;
    return submit_result;
}

static void reset(void)
{
    /* Mutex objects remain at fixed addresses; never copy initialized locks. */
    wsi.first = &new_job; wsi.stop = false;
    wsi.mailbox_coalesce = true; wsi.mailbox_blocked = false;
    wsi.mailbox_queue = (VkQueue)(uintptr_t)1; wsi.ready = (VkSemaphore)2;
    chain = (Swapchain){.serial = 1, .count = 3, .mode = VK_PRESENT_MODE_IMMEDIATE_KHR,
                        .format = VK_FORMAT_B8G8R8A8_UNORM};
    chain.released[0] = (VkSemaphore)3; chain.queued[0] = 1;
    old_job = (PresentJob){.s = &chain, .queue = wsi.mailbox_queue, .ready = 10,
                           .target = {.window = 10}};
    new_job = old_job; new_job.index = 1; new_job.ready = 11;
    presenter = (Presenter){.swapchain = (VkSwapchainKHR)4, .surface = (VkSurfaceKHR)5,
        .attached = true, .extent = {1600, 900}, .actual_mode = VK_PRESENT_MODE_MAILBOX_KHR,
        .wanted_mode = chain.mode, .owner = 1, .shown_from = &chain,
        .last_queue = old_job.queue, .last_target = old_job.target, .mailbox_ready_floor = 2};
    frame = (MimeUiFrame){.shown = true, .subsurface = true, .pixel_width = 1600, .pixel_height = 900};
    waits = (Waits){.count = 1, .semaphores = {wsi.ready},
        .stages = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT}, .values = {10}};
    counter = 11; query_result = submit_result = VK_SUCCESS;
    submissions = queries = 0; signal_submitted = false;
}

static void check(bool expected)
{
    bool actual = mailbox_release_old(&connection, &presenter, &old_job, &waits, &frame);
    assert(actual == expected);
    assert(signal_submitted == expected);
    /* The decision must never retire a job, release its CPU ownership, or claim
     * that a source was displayed. The existing worker does that after return. */
    assert(chain.queued[0] == 1 && wsi.first == &new_job);
    assert(presenter.shown_from == &chain && presenter.shown_index == 0);
    assert(!pthread_mutex_trylock(&wsi.lock)); pthread_mutex_unlock(&wsi.lock);
    assert(!pthread_mutex_trylock(&connection.queue_lock)); pthread_mutex_unlock(&connection.queue_lock);
    checks++;
}

#define REJECT(change) do { reset(); change; check(false); assert(!submissions); } while (0)

int main(void)
{
    connection.wsi = &wsi; connection.timelines = true;
    connection.fn.vkQueueSubmit = submit;
    connection.fn.vkGetSemaphoreCounterValue = counter_value;
    pthread_mutex_init(&connection.queue_lock, NULL);
    pthread_mutex_init(&wsi.lock, NULL);
    reset(); check(true); assert(submissions == 1 && queries == 1 && chain.pending[0]);
    REJECT(counter = 10); REJECT(counter = 0);
    REJECT(wsi.mailbox_coalesce = false); REJECT(wsi.mailbox_blocked = true);
    REJECT(wsi.stop = true); REJECT(wsi.mailbox_queue = (VkQueue)(uintptr_t)9);
    REJECT(new_job.s = &other); REJECT(new_job.queue = (VkQueue)(uintptr_t)9);
    REJECT(new_job.family = 1); REJECT(new_job.index = 0);
    REJECT(new_job.ready = 0); REJECT(new_job.ready = 10);
    REJECT(new_job.reshow_presenter = &presenter); REJECT(new_job.target.client.right++);
    REJECT(new_job.target.window++); REJECT(new_job.target.source++);
    REJECT(old_job.ready = presenter.mailbox_ready_floor);
    REJECT(presenter.swapchain = VK_NULL_HANDLE); REJECT(presenter.surface = VK_NULL_HANDLE);
    REJECT(presenter.hidden = true); REJECT(presenter.stale = true);
    REJECT(presenter.needs_reshow = true); REJECT(presenter.reshow_queued = true);
    REJECT(presenter.attached = false); REJECT(frame.shown = false);
    REJECT(frame.subsurface = false); REJECT(frame.pixel_width++); REJECT(frame.pixel_height++);
    REJECT(presenter.actual_mode = VK_PRESENT_MODE_FIFO_KHR);
    REJECT(presenter.actual_mode = VK_PRESENT_MODE_IMMEDIATE_KHR);
    REJECT(chain.mode = VK_PRESENT_MODE_FIFO_KHR; presenter.wanted_mode = chain.mode);
    REJECT(presenter.owner++); REJECT(presenter.last_queue = (VkQueue)(uintptr_t)9);
    REJECT(presenter.last_family++); REJECT(presenter.last_target.visible.right++);
    REJECT(presenter.want_last_until = 2000); REJECT(presenter.space = 1); REJECT(chain.space = 1);
    REJECT(presenter.pending_copy = (VkCommandBuffer)(uintptr_t)8);
    REJECT(query_result = VK_ERROR_DEVICE_LOST); assert(wsi.mailbox_blocked);
    reset(); wsi.first = NULL;
    assert(!mailbox_release_old(&connection, &presenter, &old_job, &waits, &frame) && !submissions); checks++;
    reset(); submit_result = VK_ERROR_OUT_OF_DEVICE_MEMORY; check(false);
    assert(submissions == 1 && !chain.pending[0] && wsi.mailbox_blocked);
    /* A failed skip may still fall back to the normal presenter. It must leave
     * no held lock and must not retry coalescing on a suspect connection. */
    submit_result = VK_SUCCESS; check(false); assert(submissions == 1);
    reset(); new_job.target.stamp = 100; presenter.last_target.stamp = 99; check(true);
    for (unsigned i = 0; i < 100000; i++) { reset(); counter = i & 1 ? 11 : 10; check(i & 1); }
    pthread_mutex_destroy(&wsi.lock); pthread_mutex_destroy(&connection.queue_lock);
    printf("PASS production MAILBOX decision/release: %u checks; no GPU/VM coverage claimed\n", checks);
}
