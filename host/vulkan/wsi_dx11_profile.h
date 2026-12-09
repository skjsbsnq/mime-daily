/* One bounded trace stream for explicitly tagged DX11 WSI calls. Keep it
 * separate from the generic WSI/mirror sample ring so they cannot evict it. */
#ifndef MIME_WSI_DX11_PROFILE_H
#define MIME_WSI_DX11_PROFILE_H

#define MHP_D11_ROWS 8192

enum MhpD11Span { MHP_D11_ACQUIRE, MHP_D11_JOB, MHP_D11_NATIVE };

typedef struct MhpD11Row {
    uint64_t key, swapchain, at_ns, total_ns;
    uintptr_t queue, queue_mutex;
    uint32_t index;
    enum MhpD11Span span;
    union {
        struct {
            uint64_t queued_ns, queue_lock_ns, submit_ns, queue_lock_at_ns;
            bool early;
            int result;
        } acquire;
        struct {
            uint64_t age_ns;
            uint32_t depth;
            bool async;
        } job;
        struct {
            uint64_t fence_ns, acquire_ns, record_ns, queue_lock_ns, submit_ns, swapchain_lock_ns, present_ns;
            uint64_t submit_at_ns, present_at_ns;
            uint32_t requested, actual, acquires, submits, presents;
            int acquire_result, present_result;
        } native;
    };
} MhpD11Row;

typedef struct MhpD11Trace {
    MhpD11Row *rows;
    uint64_t seen;
} MhpD11Trace;

/* Callers serialize updates with the profile lock. A failed allocation never
 * requests another allocation or affects the WSI command's result. */
static inline void MhpD11Push(MhpD11Trace *trace, const MhpD11Row *row)
{
    if (!trace->seen)
        trace->rows = malloc(MHP_D11_ROWS * sizeof(*trace->rows));
    uint64_t i = trace->seen++;
    if (trace->rows)
        trace->rows[i % MHP_D11_ROWS] = *row;
}

static inline void MhpD11Dump(MhpD11Trace *trace, uint64_t conn)
{
    unsigned long long connection = conn;
    uint64_t first = trace->seen > MHP_D11_ROWS ? trace->seen - MHP_D11_ROWS : 0;
    uint64_t kept = trace->rows ? trace->seen - first : 0;
    for (uint64_t i = 0; i < kept; i++) {
        const MhpD11Row *r = &trace->rows[(first + i) % MHP_D11_ROWS];
        unsigned long long key = r->key, chain = r->swapchain, at = r->at_ns, total = r->total_ns;
        switch (r->span) {
        case MHP_D11_ACQUIRE:
            mime_info("dx11-host conn=%llu key=%llx span=acquire chain=%llu index=%u at_ns=%llu total_ns=%llu "
                      "queued_ns=%llu queue_lock_ns=%llu submit_ns=%llu result=%d queue=%llu mutex=%llu queue_lock_at_ns=%llu early=%u",
                      connection, key, chain, r->index, at, total, (unsigned long long)r->acquire.queued_ns,
                      (unsigned long long)r->acquire.queue_lock_ns, (unsigned long long)r->acquire.submit_ns,
                      r->acquire.result, (unsigned long long)r->queue, (unsigned long long)r->queue_mutex,
                      (unsigned long long)r->acquire.queue_lock_at_ns, (unsigned)r->acquire.early);
            break;
        case MHP_D11_JOB:
            mime_info("dx11-host conn=%llu key=%llx span=job chain=%llu index=%u at_ns=%llu total_ns=%llu "
                      "age_ns=%llu depth=%u async=%u",
                      connection, key, chain, r->index, at, total, (unsigned long long)r->job.age_ns,
                      r->job.depth, (unsigned)r->job.async);
            break;
        case MHP_D11_NATIVE:
            mime_info("dx11-host conn=%llu key=%llx span=native chain=%llu index=%u at_ns=%llu total_ns=%llu "
                      "requested=%u actual=%u acquires=%u submits=%u presents=%u acquire_result=%d present_result=%d "
                      "queue=%llu mutex=%llu",
                      connection, key, chain, r->index, at, total, r->native.requested, r->native.actual,
                      r->native.acquires, r->native.submits, r->native.presents, r->native.acquire_result,
                      r->native.present_result, (unsigned long long)r->queue, (unsigned long long)r->queue_mutex);
            mime_info("dx11-host conn=%llu key=%llx span=native_stages fence_ns=%llu acquire_ns=%llu record_ns=%llu "
                      "queue_lock_ns=%llu submit_ns=%llu swapchain_lock_ns=%llu present_ns=%llu "
                      "submit_at_ns=%llu present_at_ns=%llu",
                      connection, key, (unsigned long long)r->native.fence_ns, (unsigned long long)r->native.acquire_ns,
                      (unsigned long long)r->native.record_ns, (unsigned long long)r->native.queue_lock_ns,
                      (unsigned long long)r->native.submit_ns, (unsigned long long)r->native.swapchain_lock_ns,
                      (unsigned long long)r->native.present_ns, (unsigned long long)r->native.submit_at_ns,
                      (unsigned long long)r->native.present_at_ns);
            break;
        }
    }
    if (trace->seen)
        mime_info("dx11-host-summary v=1 conn=%llu kept=%llu overwritten=%llu dropped=%llu", connection,
                  (unsigned long long)kept, trace->rows ? (unsigned long long)first : 0ull,
                  trace->rows ? 0ull : (unsigned long long)trace->seen);
    free(trace->rows);
}

#endif
