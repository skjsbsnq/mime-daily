"""Run the Linux GPU ring worker with mocked command execution and IRQ delivery.

Use an optional source directory to check the same tests against an older tree.
Neither a guest nor a Vulkan device is required.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
gpu = (root / 'host/linux/gpu.c').read_text()
worker = gpu[gpu.index('/* spins a little before sleeping:'):gpu.index('/* ---------------------------------------------------------------- hypercalls */')]
if 'static bool channel_lost(' in gpu:
    reader = gpu[gpu.index('static bool channel_lost('):gpu.index('static void lose(')]
else:
    reader = ''
fence = gpu[gpu.index('static void signal_fence('):gpu.index('static void submit_batch(')]

prefix = r'''
#define _GNU_SOURCE
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <mime/gpu.h>
#include <mime/abi.h>

typedef struct MimeWake MimeWake;
typedef struct {
    MimeGpuHeader *hdr;
    unsigned char *ring;
    void *vm;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    MimeWake *kick;
    uint64_t batch_ns, deferred_fence;
    bool batch, stop, kicked, lose_on_execute;
    unsigned executed, commits, interrupts;
} Channel;

static void mime_set_thread_name(const char *name) { (void)name; }
static void cpu_relax(void) { __asm__ volatile("" ::: "memory"); }
static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
static uint64_t now_ns(void) { return (uint64_t)(now_s() * 1000000000.0); }
static bool mime_wake_wait(MimeWake *wake, uint32_t ms)
{
    (void)wake;
    nanosleep(&(struct timespec){0, (long)ms * 1000000}, nullptr);
    return false;
}
static void lose(Channel *c, const char *why)
{
    (void)why;
    __atomic_store_n(&c->hdr->lost, 1, __ATOMIC_RELEASE);
}
static uint32_t execute(Channel *c, const MimeGpuCmd *cmd, uint32_t available)
{
    (void)available;
    if (cmd->op == MIME_GPU_NOP)
        c->executed++;
    if (c->lose_on_execute)
        lose(c, "simulated loss during command execution");
    return cmd->size;
}
static void commit(Channel *c, uint64_t fence)
{
    (void)fence;
    c->commits++;
    c->batch = false;
}
static void mime_vm_raise_irq(void *vm, uint32_t irq)
{
    if (irq == MIME_IRQ_GPU)
        ((Channel *)vm)->interrupts++;
}
'''

cases = r'''
static void request_stop(Channel *c)
{
    pthread_mutex_lock(&c->lock);
    __atomic_store_n(&c->stop, true, __ATOMIC_RELEASE);
    pthread_cond_signal(&c->cond);
    pthread_mutex_unlock(&c->lock);
}

static bool wait_until_idle(Channel *c)
{
    double end = now_s() + 2.0;
    do {
        pthread_mutex_lock(&c->lock);
        bool idle = c->hdr->host_idle;
        pthread_mutex_unlock(&c->lock);
        if (idle)
            return true;
        nanosleep(&(struct timespec){0, 1000 * 1000}, nullptr);
    } while (now_s() < end);
    return false;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    const char *name = argv[1];
    bool pre_lost = !strcmp(name, "lost with unread records");
    bool mid_lost = !strcmp(name, "loss after executing the first record");
    bool idle_lost = !strcmp(name, "asynchronous loss while idle");
    bool normal = !strcmp(name, "normal drain and wake");
    if (!pre_lost && !mid_lost && !idle_lost && !normal)
        return 2;

    MimeGpuCmd ring[] = {{MIME_GPU_NOP, sizeof(MimeGpuCmd)}, {MIME_GPU_NOP, sizeof(MimeGpuCmd)}};
    MimeGpuHeader hdr = {.put = idle_lost ? 0 : normal ? sizeof(*ring) : sizeof(ring),
                         .lost = pre_lost, .wait_fence = !normal};
    Channel c = {.hdr = &hdr, .ring = (unsigned char *)ring, .vm = &c,
                 .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER,
                 .lose_on_execute = mid_lost};
    pthread_t thread;
    if (pthread_create(&thread, nullptr, channel_main, &c))
        return 2;

    if (normal || idle_lost) {
        if (!wait_until_idle(&c)) {
            fprintf(stderr, "FAIL %s: worker never became idle\n", name);
            return 1;
        }
        pthread_mutex_lock(&c.lock);
        if (normal) {
            __atomic_store_n(&hdr.put, sizeof(ring), __ATOMIC_RELEASE);
            c.kicked = true;
            pthread_cond_signal(&c.cond);
        } else {
            /* The retire thread can publish loss without another ring kick. */
            lose(&c, "simulated asynchronous device loss");
        }
        pthread_mutex_unlock(&c.lock);
        if (normal) {
            double end = now_s() + 2.0;
            while (__atomic_load_n(&hdr.get, __ATOMIC_ACQUIRE) != sizeof(ring) && now_s() < end)
                nanosleep(&(struct timespec){0, 1000 * 1000}, nullptr);
        }
    }

    if (!idle_lost)
        request_stop(&c);
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 2;
    if (pthread_timedjoin_np(thread, nullptr, &deadline)) {
        fprintf(stderr, "FAIL %s: worker did not exit\n", name);
        return 1;
    }

    unsigned count = normal ? 2 : mid_lost ? 1 : 0;
    uint64_t done = normal ? 0 : UINT64_MAX >> 1;
    bool pass = c.executed == count && hdr.get == hdr.put && hdr.done_fence == done &&
                c.interrupts == !normal && c.commits == 1 && !hdr.host_idle;
    printf("%s %s: records=%u read=%llu/%llu fence=%llu irq=%u flushes=%u\n",
           pass ? "PASS" : "FAIL", name, c.executed, (unsigned long long)hdr.get,
           (unsigned long long)hdr.put, (unsigned long long)hdr.done_fence, c.interrupts, c.commits);
    pthread_cond_destroy(&c.cond);
    pthread_mutex_destroy(&c.lock);
    return !pass;
}
'''

with tempfile.TemporaryDirectory(prefix='mime-gpu-lost-channel-') as tmp:
    src = Path(tmp) / 'worker.c'
    exe = src.with_suffix('')
    src.write_text(prefix + fence + reader + worker + cases)
    subprocess.run(['clang', '-std=gnu23', '-O1', '-g', '-pthread', '-I', str(root / 'include'),
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(src), '-o', str(exe)], check=True)
    results = [subprocess.run([exe, case], timeout=6).returncode for case in
               ['lost with unread records', 'loss after executing the first record',
                'asynchronous loss while idle', 'normal drain and wake']]
    sys.exit(any(results))
