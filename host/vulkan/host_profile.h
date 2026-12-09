/* Per-connection, bounded host timing diagnostics. No I/O until all connection
 * workers stop. Owners time work before calling these aggregation helpers. */
#ifndef MIME_VK_HOST_PROFILE_H
#define MIME_VK_HOST_PROFILE_H

#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#include "wsi_dx11_profile.h"

#define MHP_METRICS 128
#define MHP_COUNTERS 128
#define MHP_BUCKETS 256
#define MHP_TRACES 512

typedef struct MhpMetric {
    const char *name;
    uint64_t count, total, maximum, buckets[MHP_BUCKETS];
} MhpMetric;
typedef struct MhpCounter { const char *name; uint64_t value; } MhpCounter;
typedef struct MhpTraceRow {
    const char *event;
    uint64_t id, object, value, at, duration, extra;
} MhpTraceRow;
typedef struct MimeHostProfile {
    pthread_mutex_t lock;
    uint64_t opened, next_id, trace_seen, metrics_lost, counters_lost;
    unsigned metric_count, counter_count;
    MhpMetric metrics[MHP_METRICS];
    MhpCounter counters[MHP_COUNTERS];
    MhpTraceRow traces[MHP_TRACES];
    MhpD11Trace d11;
} MimeHostProfile;

static inline void MhpD11Record(MimeHostProfile *p, const MhpD11Row *row)
{
    pthread_mutex_lock(&p->lock);
    MhpD11Push(&p->d11, row);
    pthread_mutex_unlock(&p->lock);
}

static inline MimeHostProfile *MhpCreate(void)
{
    const char *enabled = getenv("MIME_VK_HOST_PROFILE");
    if (!enabled || strcmp(enabled, "1"))
        return nullptr;
    MimeHostProfile *p = calloc(1, sizeof(*p));
    if (p) {
        if (pthread_mutex_init(&p->lock, nullptr)) { free(p); return nullptr; }
        p->opened = mime_now_ns();
    }
    return p;
}

static inline unsigned MhpBucket(uint64_t ns)
{
    if (ns < 8) return (unsigned)ns;
    unsigned exponent = 63u - (unsigned)__builtin_clzll(ns);
    unsigned n = 8 + (exponent - 3) * 8 + (unsigned)((ns >> (exponent - 3)) - 8);
    return n < MHP_BUCKETS ? n : MHP_BUCKETS - 1;
}
static inline uint64_t MhpUpper(unsigned n)
{
    if (n < 8) return n;
    if (n == MHP_BUCKETS - 1) return UINT64_MAX;
    unsigned exponent = (n - 8) / 8 + 3;
    return ((uint64_t)(9 + (n - 8) % 8) << (exponent - 3)) - 1;
}
static inline void MhpAdd(MimeHostProfile *p, const char *name, uint64_t ns)
{
    if (!p) return;
    pthread_mutex_lock(&p->lock);
    unsigned i = 0;
    while (i < p->metric_count && strcmp(p->metrics[i].name, name)) i++;
    if (i == MHP_METRICS) { p->metrics_lost++; pthread_mutex_unlock(&p->lock); return; }
    if (i == p->metric_count) { p->metrics[i].name = name; p->metric_count++; }
    MhpMetric *s = &p->metrics[i];
    s->count++; s->total += ns;
    if (ns > s->maximum) s->maximum = ns;
    s->buckets[MhpBucket(ns)]++;
    pthread_mutex_unlock(&p->lock);
}
static inline void MhpCount(MimeHostProfile *p, const char *name, uint64_t delta)
{
    if (!p) return;
    pthread_mutex_lock(&p->lock);
    unsigned i = 0;
    while (i < p->counter_count && strcmp(p->counters[i].name, name)) i++;
    if (i == MHP_COUNTERS) { p->counters_lost++; pthread_mutex_unlock(&p->lock); return; }
    if (i == p->counter_count) { p->counters[i].name = name; p->counter_count++; }
    p->counters[i].value += delta;
    pthread_mutex_unlock(&p->lock);
}
static inline uint64_t MhpNextId(MimeHostProfile *p)
{
    if (!p) return 0;
    pthread_mutex_lock(&p->lock);
    uint64_t id = ++p->next_id;
    pthread_mutex_unlock(&p->lock);
    return id;
}
static inline void MhpTrace(MimeHostProfile *p, const char *event, uint64_t id, uint64_t object, uint64_t value,
                            uint64_t at_ns, uint64_t duration_ns, uint64_t extra)
{
    if (!p) return;
    pthread_mutex_lock(&p->lock);
    p->traces[p->trace_seen++ % MHP_TRACES] = (MhpTraceRow){event,id,object,value,at_ns,duration_ns,extra};
    pthread_mutex_unlock(&p->lock);
}
static inline uint64_t MhpQuantile(const MhpMetric *s, unsigned pct)
{
    uint64_t need = s->count / 100 * pct + (s->count % 100 * pct + 99) / 100, count = 0;
    for (unsigned i = 0; i < MHP_BUCKETS; i++) {
        count += s->buckets[i];
        if (count >= need) return MhpUpper(i);
    }
    return s->maximum;
}
/* Called only after connection/presenter/watcher workers have joined. */
static inline void MhpDestroy(MimeHostProfile *p, uint64_t connection)
{
    if (!p) return;
    mime_info("mvh-profile conn=%llu begin=1 opened_ns=%llu unit=ns", (unsigned long long)connection,
              (unsigned long long)p->opened);
    for (unsigned i = 0; i < p->metric_count; i++) {
        MhpMetric *s = &p->metrics[i];
        mime_info("mvh-profile conn=%llu metric=%s count=%llu total_ns=%llu max_ns=%llu p50_upper_ns=%llu p95_upper_ns=%llu p99_upper_ns=%llu",
                  (unsigned long long)connection, s->name, (unsigned long long)s->count,
                  (unsigned long long)s->total, (unsigned long long)s->maximum,
                  (unsigned long long)MhpQuantile(s,50),(unsigned long long)MhpQuantile(s,95),
                  (unsigned long long)MhpQuantile(s,99));
    }
    for (unsigned i = 0; i < p->counter_count; i++)
        mime_info("mvh-profile conn=%llu counter=%s value=%llu",(unsigned long long)connection,
                  p->counters[i].name,(unsigned long long)p->counters[i].value);
    uint64_t first = p->trace_seen > MHP_TRACES ? p->trace_seen - MHP_TRACES : 0;
    for (uint64_t i = first; i < p->trace_seen; i++) {
        MhpTraceRow *t = &p->traces[i % MHP_TRACES];
        mime_info("mvh-profile conn=%llu trace=%s id=%llu object=%llu value=%llu at_ns=%llu duration_ns=%llu extra=%llu",
                  (unsigned long long)connection,t->event,(unsigned long long)t->id,(unsigned long long)t->object,
                  (unsigned long long)t->value,(unsigned long long)t->at,(unsigned long long)t->duration,
                  (unsigned long long)t->extra);
    }
    mime_info("mvh-profile conn=%llu end=1 metrics=%u counters=%u traces=%llu overwritten=%llu metrics_lost=%llu counters_lost=%llu",
              (unsigned long long)connection,p->metric_count,p->counter_count,
              (unsigned long long)(p->trace_seen-first),(unsigned long long)first,
              (unsigned long long)p->metrics_lost,(unsigned long long)p->counters_lost);
    MhpD11Dump(&p->d11, connection);
    pthread_mutex_destroy(&p->lock);
    free(p);
}
#endif
