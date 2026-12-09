/*
 * Opt-in guest CPU wall-time diagnostics shared by D3D11 and D3D12. No I/O in
 * the measured loop. A positive environment value selects one call in N;
 * absent, zero, invalid or oversized values leave the profiler unallocated.
 * Owners serialize access exactly as they serialize their context/swapchain.
 */
#ifndef MIME_STAGE_PROFILE_H
#define MIME_STAGE_PROFILE_H

#define MIME_STAGE_PROFILE_STAGES 20
#define MIME_STAGE_PROFILE_COUNTERS 20
#define MIME_STAGE_PROFILE_BUCKETS 256

typedef struct MimeStageStat {
    UINT64 count, total, maximum;
    UINT64 buckets[MIME_STAGE_PROFILE_BUCKETS];
} MimeStageStat;

typedef struct MimeStageProfile {
    UINT period;
    UINT64 calls, samples, frequency, clock_pair_total, clock_pair_min;
    MimeStageStat stages[MIME_STAGE_PROFILE_STAGES];
    UINT64 counters[MIME_STAGE_PROFILE_COUNTERS];
} MimeStageProfile;

static inline UINT64 MimeStageProfileNow(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (UINT64)now.QuadPart;
}

static inline UINT MimeStageProfilePeriod(const char *environment)
{
    char value[16];
    DWORD length = GetEnvironmentVariableA(environment, value, sizeof(value));
    if (!length || length >= sizeof(value))
        return 0;
    UINT period = 0;
    for (DWORD i = 0; i < length; i++) {
        if (value[i] < '0' || value[i] > '9' || period > 4096)
            return 0;
        period = period * 10 + value[i] - '0';
    }
    return period <= 4096 ? period : 0;
}

static inline MimeStageProfile *MimeStageProfileCreate(const char *environment)
{
    UINT period = MimeStageProfilePeriod(environment);
    if (!period)
        return nullptr;
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        return nullptr;
    MimeStageProfile *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*p));
    if (!p)
        return nullptr;
    p->period = period;
    p->frequency = (UINT64)frequency.QuadPart;
    p->clock_pair_min = ~(UINT64)0;
    for (UINT i = 0; i < 256; i++) {
        UINT64 begin = MimeStageProfileNow();
        UINT64 ticks = MimeStageProfileNow() - begin;
        p->clock_pair_total += ticks;
        if (ticks < p->clock_pair_min)
            p->clock_pair_min = ticks;
    }
    return p;
}

static inline BOOL MimeStageProfileSample(MimeStageProfile *p)
{
    if (!p || p->calls++ % p->period)
        return FALSE;
    p->samples++;
    return TRUE;
}

/* Exact buckets for 0..7 ticks; eight subdivisions per power of two after
 * that. Percentiles are bucket upper bounds, never exact observations. The
 * final bucket saturates and reports UINT64_MAX as its upper bound. */
static inline UINT MimeStageProfileBucket(UINT64 ticks)
{
    if (ticks < 8)
        return (UINT)ticks;
    UINT exponent = 63u - (UINT)__builtin_clzll(ticks);
    UINT index = 8 + (exponent - 3) * 8 + (UINT)((ticks >> (exponent - 3)) - 8);
    return index < MIME_STAGE_PROFILE_BUCKETS ? index : MIME_STAGE_PROFILE_BUCKETS - 1;
}

static inline UINT64 MimeStageProfileUpper(UINT index)
{
    if (index < 8)
        return index;
    if (index == MIME_STAGE_PROFILE_BUCKETS - 1)
        return ~(UINT64)0;
    UINT exponent = (index - 8) / 8 + 3;
    return ((UINT64)(9 + (index - 8) % 8) << (exponent - 3)) - 1;
}

static inline void MimeStageProfileAdd(MimeStageProfile *p, UINT stage, UINT64 ticks)
{
    MimeStageStat *s = &p->stages[stage];
    s->count++;
    s->total += ticks;
    if (ticks > s->maximum)
        s->maximum = ticks;
    s->buckets[MimeStageProfileBucket(ticks)]++;
}

static inline UINT64 MimeStageProfileQuantile(const MimeStageStat *s, UINT percent)
{
    if (!s->count)
        return 0;
    UINT64 target = (s->count / 100) * percent + ((s->count % 100) * percent + 99) / 100;
    UINT64 count = 0;
    for (UINT i = 0; i < MIME_STAGE_PROFILE_BUCKETS; i++) {
        count += s->buckets[i];
        if (count >= target)
            return MimeStageProfileUpper(i);
    }
    return s->maximum;
}

static inline void MimeStageProfileDestroy(MimeStageProfile *p, const char *api, const void *object,
                                           const char *const *stages, UINT stage_count,
                                           const char *const *counters, UINT counter_count,
                                           void (*log)(const char *, ...))
{
    if (!p)
        return;
    /* The machine debug channel caps each message at 160 bytes. Keep records
     * short; readers merge records by api/object/stage before validating them. */
    log("mime-profile api=%s object=%p period=%u calls=%llu samples=%llu",
        api, object, p->period, p->calls, p->samples);
    log("mime-profile api=%s object=%p frequency=%llu clock_pair_count=256", api, object, p->frequency);
    log("mime-profile api=%s object=%p clock_pair_total=%llu clock_pair_min=%llu",
        api, object, p->clock_pair_total, p->clock_pair_min);
    for (UINT i = 0; i < stage_count; i++) {
        const MimeStageStat *s = &p->stages[i];
        log("mime-profile api=%s object=%p stage=%s count=%llu total_ticks=%llu",
            api, object, stages[i], s->count, s->total);
        log("mime-profile api=%s object=%p stage=%s max_ticks=%llu p50_upper_ticks=%llu",
            api, object, stages[i], s->maximum, MimeStageProfileQuantile(s, 50));
        log("mime-profile api=%s object=%p stage=%s p95_upper_ticks=%llu p99_upper_ticks=%llu",
            api, object, stages[i], MimeStageProfileQuantile(s, 95), MimeStageProfileQuantile(s, 99));
    }
    for (UINT i = 0; i < counter_count; i++)
        log("mime-profile api=%s object=%p counter=%s value=%llu", api, object, counters[i], p->counters[i]);
    HeapFree(GetProcessHeap(), 0, p);
}

#endif
