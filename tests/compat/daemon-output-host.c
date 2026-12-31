/* Exercise the actual daemon writer with real stream backpressure and no VM. */
#include "../../host/daemon.c"
#include <assert.h>

static void open_pair(PendingRun *run, int pair[2])
{
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    int capacity = 4096;
    assert(!setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &capacity, sizeof(capacity)));
    *run = (PendingRun){.fd = pair[0], .used = true};
}

static void push(PendingRun *run, uint32_t type, void *bytes, uint32_t size)
{
    pthread_mutex_lock(&g_runs_lock);
    assert(!run->finished);
    send_run_locked(run, type, bytes, size);
    pthread_mutex_unlock(&g_runs_lock);
}

static void expect(int fd, uint32_t type, const void *bytes, size_t size)
{
    MimeIpcHeader h;
    void *payload;
    assert(mime_ipc_recv(fd, &h, &payload));
    assert(h.type == type && h.size == size && !memcmp(payload, bytes, size));
    free(payload);
}

static void finish(PendingRun *run, int pair[2])
{
    close(pair[1]);
    pthread_mutex_lock(&g_runs_lock);
    while (run->head || run->serving != run->next_write)
        pthread_cond_wait(&g_writers, &g_runs_lock);
    assert(!run->tail && !run->buffered && run->finished);
    pthread_mutex_unlock(&g_runs_lock);
    close(pair[0]);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    PendingRun slow, fast;
    int a[2], b[2], code = 42;
    static uint8_t data[65536];
    open_pair(&slow, a);
    open_pair(&fast, b);
    for (int i = 0; i < 32; i++) {
        memset(data, i, sizeof(data));
        push(&slow, i & 1 ? MIME_IPC_STDERR : MIME_IPC_OUTPUT, data, sizeof(data));
    }
    push(&slow, MIME_IPC_EXIT, &code, sizeof(code));
    /* A different run must finish before the slow reader resumes. */
    push(&fast, MIME_IPC_EXIT, &code, sizeof(code));
    expect(b[1], MIME_IPC_EXIT, &code, sizeof(code));
    finish(&fast, b);
    for (int i = 0; i < 32; i++) {
        memset(data, i, sizeof(data));
        expect(a[1], i & 1 ? MIME_IPC_STDERR : MIME_IPC_OUTPUT, data, sizeof(data));
    }
    expect(a[1], MIME_IPC_EXIT, &code, sizeof(code));
    finish(&slow, a);
    /* Fill the socket before the first reply to force EAGAIN at offset zero. */
    open_pair(&slow, a);
    ssize_t n = send(a[0], data, sizeof(data), MSG_DONTWAIT);
    assert(n > 0 && send(a[0], data, 1, MSG_DONTWAIT) < 0 && errno == EAGAIN);
    push(&slow, MIME_IPC_ERROR, data, sizeof(data));
    assert(recv(a[1], data, n, MSG_WAITALL) == n);
    expect(a[1], MIME_IPC_ERROR, data, sizeof(data));
    assert(!recv(a[1], data, 1, 0));
    finish(&slow, a);
    for (int i = 0; i < 32; i++) {
        open_pair(&slow, a);
        push(&slow, MIME_IPC_OUTPUT, data, sizeof(data));
        finish(&slow, a);
    }
    /* A reader that never resumes hits the per-run limit. Its worker must
     * release the queue and give the global budget back to other runs. */
    open_pair(&slow, a);
    pthread_mutex_lock(&g_runs_lock);
    for (size_t i = 0; !slow.finished && i <= RUN_OUTPUT_LIMIT / sizeof(data); i++) {
        send_run_locked(&slow, MIME_IPC_OUTPUT, data, sizeof(data));
        assert(slow.buffered <= RUN_OUTPUT_LIMIT && g_buffered == slow.buffered);
    }
    assert(slow.finished);
    pthread_mutex_unlock(&g_runs_lock);
    finish(&slow, a);
    assert(!g_buffered);
    puts("daemon-output-host: PASS");
}
