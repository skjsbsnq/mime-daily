/* HWND Present diagnostics. Store raw QPC ticks and dump only at release. */
#ifndef MIME_D3D11_PRESENT_PROFILE_H
#define MIME_D3D11_PRESENT_PROFILE_H

#include "stage_profile.h"
#include <mime/mvk_wsi_trace.h>

#define D11P_ROWS 2048

enum D11PresentStage {
    D11P_CONTEXT_LOCK, D11P_PRELUDE, D11P_SLOT_WAIT, D11P_ACQUIRE, D11P_RECORD, D11P_SUBMIT,
    D11P_QUEUE_LOCK, D11P_WIRE_PRESENT, D11P_LATENCY_WAIT, D11P_FINISH, D11P_STAGE_COUNT,
};

typedef struct D11PresentSample {
    UINT64 key, call, start, last, total;
    UINT64 ticks[D11P_STAGE_COUNT];
    UINT64 submit_serial, slot_target, latency_target;
    UINT stage, mask, interval, flags, latency;
    UINT delay_ms;
    UINT64 sleep_begin, sleep_end;
    HRESULT result;
} D11PresentSample;

typedef struct D11PresentProfile {
    MvkTracedAcquire traced_acquire;
    MvkTracedPresent traced_present;
    alignas(8) volatile LONG64 calls;
    SRWLOCK rows_lock;
    UINT64 samples, frequency;
    UINT period, pid;
    D11PresentSample rows[D11P_ROWS];
} D11PresentProfile;

static inline D11PresentProfile *D11PresentProfileCreate(const D3dVk *vk)
{
    DWORD error = GetLastError();
    UINT period = MimeStageProfilePeriod("MIME_D3D11_PRESENT_PROFILE");
    LARGE_INTEGER frequency;
    D11PresentProfile *p = nullptr;
    if (period && QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0) {
        p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*p));
        if (p) {
            p->period = period;
            p->pid = GetCurrentProcessId();
            p->frequency = (UINT64)frequency.QuadPart;
            p->traced_acquire = (MvkTracedAcquire)vk->vkGetDeviceProcAddr(vk->device, MVK_WSI_TRACED_ACQUIRE);
            p->traced_present = (MvkTracedPresent)vk->vkGetDeviceProcAddr(vk->device, MVK_WSI_TRACED_PRESENT);
        }
    }
    SetLastError(error);
    return p;
}

/* Counting is safe before the immediate-context lock; the ring has its own
 * lock so a sampled call can report pacing after releasing the context. Stop before the 32-bit per-PID portion
 * of a key could ever repeat. Probe keys are meaningful only within one log. */
static inline BOOL D11PresentBegin(D11PresentProfile *p, D11PresentSample *row, UINT interval, UINT flags)
{
    static alignas(8) volatile LONG64 next_key;
    UINT64 call = (UINT64)InterlockedIncrement64(&p->calls);
    if ((call - 1) % p->period)
        return FALSE;
    UINT64 seq = (UINT64)InterlockedIncrement64(&next_key);
    if (!seq || seq > UINT32_MAX)
        return FALSE;
    *row = (D11PresentSample){.key = ((UINT64)p->pid << 32) | seq, .call = call, .interval = interval, .flags = flags,
                              .mask = 1u << D11P_CONTEXT_LOCK};
    row->start = row->last = MimeStageProfileNow();
    return TRUE;
}

static inline void D11PresentNext(D11PresentSample *row, enum D11PresentStage stage)
{
    if (!row)
        return;
    UINT64 now = MimeStageProfileNow();
    row->ticks[row->stage] += now - row->last;
    row->last = now;
    row->stage = stage;
    row->mask |= 1u << stage;
}

static inline void D11PresentEnd(D11PresentSample *row, HRESULT result)
{
    UINT64 now = MimeStageProfileNow();
    row->ticks[row->stage] += now - row->last;
    row->total = now - row->start;
    row->result = result;
}

static inline void D11PresentPublish(D11PresentProfile *p, const D11PresentSample *row)
{
    AcquireSRWLockExclusive(&p->rows_lock);
    p->rows[p->samples++ % D11P_ROWS] = *row;
    ReleaseSRWLockExclusive(&p->rows_lock);
}

static inline void D11PresentProfileDestroy(D11PresentProfile *p, const void *object)
{
    if (!p)
        return;
    UINT64 first = p->samples > D11P_ROWS ? p->samples - D11P_ROWS : 0;
    D3dLog("dx11-guest-summary v=1 pid=%u object=%p hz=%llu period=%u", p->pid, object, p->frequency, p->period);
    for (UINT64 i = first; i < p->samples; i++) {
        const D11PresentSample *r = &p->rows[i % D11P_ROWS];
        D3dLog("dx11-pace key=%llx request_ms=%u sleep_begin=%llu sleep_end=%llu", r->key, r->delay_ms,
               r->sleep_begin, r->sleep_end);
        /* All records must fit the 160-byte guest debug channel even with
         * maximum-width integers. Split the record into keyed groups. */
        D3dLog("dx11-guest key=%llx call=%llu at=%llu total=%llu mask=%x object=%p", r->key, r->call, r->start,
               r->total, r->mask, object);
        D3dLog("dx11-guest key=%llx hz=%llu interval=%u flags=%x result=%x latency=%u", r->key, p->frequency,
               r->interval, r->flags, (UINT)r->result, r->latency);
        D3dLog("dx11-guest key=%llx serial=%llu slot_target=%llu latency_target=%llu", r->key, r->submit_serial,
               r->slot_target, r->latency_target);
        D3dLog("dx11-guest key=%llx ticks0=%llx,%llx,%llx,%llx,%llx", r->key, r->ticks[0], r->ticks[1], r->ticks[2],
               r->ticks[3], r->ticks[4]);
        D3dLog("dx11-guest key=%llx ticks5=%llx,%llx,%llx,%llx,%llx", r->key, r->ticks[5], r->ticks[6], r->ticks[7],
               r->ticks[8], r->ticks[9]);
    }
    D3dLog("dx11-guest-summary v=1 pid=%u object=%p calls=%llu kept=%llu overwritten=%llu", p->pid, object,
           (UINT64)p->calls, p->samples - first, first);
    HeapFree(GetProcessHeap(), 0, p);
}

static_assert(D11P_STAGE_COUNT == 10, "update the Present trace format");
#endif
