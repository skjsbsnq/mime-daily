/*
 * the process's connection to the host vulkan driver: calls are encoded into
 * per thread scratch memory, then copied into the ring in order. queries wait
 * for their reply; everything else returns at once.
 */
#include "mvk_guest.h"

#include <stdarg.h>

NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkOpen(PVOID *base);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkAlloc(SIZE_T size, PVOID *base, PULONG64 pa);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkFree(PVOID base);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkKick(void);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkWait(ULONG64 serial, ULONG timeout_100ns);

int _fltused = 0x9875;

static uint8_t *g_base;
static MvkHeader *g_header;
static uint8_t *g_ring, *g_reply;
static SRWLOCK g_connect_lock = SRWLOCK_INIT;
static SRWLOCK g_ring_lock = SRWLOCK_INIT;
static SRWLOCK g_reply_lock = SRWLOCK_INIT;
static uint64_t g_serial;
static DWORD g_tls = TLS_OUT_OF_INDEXES;

void mvk_log(const char *fmt, ...)
{
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(text, sizeof(text) - 2, fmt, ap);
    va_end(ap);
    if (n < 0 || n > (int)sizeof(text) - 2)
        n = (int)sizeof(text) - 2;
    text[n++] = '\n';
    text[n] = 0;
    OutputDebugStringA(text);
}

/* Win32k retains this process's ring until exit. Its producer must retain its
 * lock, sequence and object-ID state for the same lifetime. */
static BOOL runtime_pinned;

BOOL mvk_connect(void)
{
    if (__atomic_load_n(&g_header, __ATOMIC_ACQUIRE))
        return TRUE;
    AcquireSRWLockExclusive(&g_connect_lock);
    if (!g_header) {
        HMODULE self;
        if (!runtime_pinned)
            runtime_pinned = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                                (LPCWSTR)(const void *)&runtime_pinned, &self);
        DWORD tls = runtime_pinned ? TlsAlloc() : TLS_OUT_OF_INDEXES;
        if (tls != TLS_OUT_OF_INDEXES) {
            PVOID base = nullptr;
            if (NT_SUCCESS(NtGdiMimeVkOpen(&base)) && base) {
                g_tls = tls;
                g_base = base;
                g_ring = g_base + MVK_RING_OFFSET;
                g_reply = g_base + MVK_REPLY_OFFSET;
                __atomic_store_n(&g_header, (MvkHeader *)g_base, __ATOMIC_RELEASE);
            } else {
                TlsFree(tls);
            }
        }
    }
    BOOL connected = g_header != nullptr;
    ReleaseSRWLockExclusive(&g_connect_lock);
    return connected;
}

/* ------------------------------------------------------------------ ids */

/* ids are reused once their object is destroyed, safe since the host runs both in ring order. */
static SRWLOCK g_id_lock = SRWLOCK_INIT;
static uint64_t g_next_id = 1;
static uint64_t *g_free_ids;
static size_t g_free_count, g_free_capacity;
static uint64_t *g_quarantined_ids;
static size_t g_quarantined_count, g_quarantined_capacity;
/* If storage runs out, conservatively retain the range of unrecorded IDs. */
static uint64_t g_quarantine_lo = UINT64_MAX, g_quarantine_hi;

static BOOL id_is_quarantined_locked(uint64_t id)
{
    if (id >= g_quarantine_lo && id <= g_quarantine_hi)
        return TRUE;
    for (size_t i = 0; i < g_quarantined_count; i++)
        if (g_quarantined_ids[i] == id)
            return TRUE;
    return FALSE;
}

void mvk_quarantine_id(uint64_t id)
{
    if (!id)
        return;
    AcquireSRWLockExclusive(&g_id_lock);
    if (!id_is_quarantined_locked(id)) {
        if (g_quarantined_count == g_quarantined_capacity) {
            size_t n = g_quarantined_capacity ? g_quarantined_capacity * 2 : 64;
            uint64_t *list = n > g_quarantined_capacity && n <= SIZE_MAX / sizeof(*list)
                           ? HeapAlloc(GetProcessHeap(), 0, n * sizeof(*list)) : nullptr;
            if (list) {
                if (g_quarantined_ids) {
                    memcpy(list, g_quarantined_ids, g_quarantined_count * sizeof(*list));
                    HeapFree(GetProcessHeap(), 0, g_quarantined_ids);
                }
                g_quarantined_ids = list;
                g_quarantined_capacity = n;
            }
        }
        if (g_quarantined_count < g_quarantined_capacity) {
            g_quarantined_ids[g_quarantined_count++] = id;
        } else {
            if (id < g_quarantine_lo)
                g_quarantine_lo = id;
            if (id > g_quarantine_hi)
                g_quarantine_hi = id;
        }
    }
    ReleaseSRWLockExclusive(&g_id_lock);
}

uint64_t mvk_new_id(void)
{
    AcquireSRWLockExclusive(&g_id_lock);
    uint64_t id;
    do {
        id = g_free_count ? g_free_ids[--g_free_count] : g_next_id++;
    } while (id_is_quarantined_locked(id));
    ReleaseSRWLockExclusive(&g_id_lock);
    return id;
}

void mvk_free_id(uint64_t id)
{
    if (!id)
        return;
    AcquireSRWLockExclusive(&g_id_lock);
    if (id_is_quarantined_locked(id)) {
        ReleaseSRWLockExclusive(&g_id_lock);
        return;
    }
    if (g_free_count == g_free_capacity) {
        size_t n = g_free_capacity ? g_free_capacity * 2 : 4096;
        uint64_t *list = HeapAlloc(GetProcessHeap(), 0, n * sizeof(uint64_t));
        if (list) {
            if (g_free_ids) {
                memcpy(list, g_free_ids, g_free_count * sizeof(uint64_t));
                HeapFree(GetProcessHeap(), 0, g_free_ids);
            }
            g_free_ids = list;
            g_free_capacity = n;
        }
    }
    if (g_free_count < g_free_capacity)
        g_free_ids[g_free_count++] = id;
    ReleaseSRWLockExclusive(&g_id_lock);
}

uint64_t mvk_dispatch_id(const void *object)
{
    return object ? ((const MvkObject *)object)->id : 0;
}

/* ------------------------------------------------------------------ blocks */

typedef struct Deferred {
    struct Deferred *next;
    void *base;
    uint64_t serial;
} Deferred;

static SRWLOCK g_block_lock = SRWLOCK_INIT;
static Deferred *g_deferred;

void *mvk_block_alloc(SIZE_T size, ULONG64 *pa)
{
    PVOID base = nullptr;
    if (!mvk_connect() || !NT_SUCCESS(NtGdiMimeVkAlloc(size, &base, pa)))
        return nullptr;
    return base;
}

static void release_deferred(void)
{
    uint64_t done = g_header ? __atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) : ~0ull;
    AcquireSRWLockExclusive(&g_block_lock);
    for (Deferred **link = &g_deferred; *link;) {
        Deferred *d = *link;
        if (d->serial <= done) {
            *link = d->next;
            NtGdiMimeVkFree(d->base);
            HeapFree(GetProcessHeap(), 0, d);
        } else {
            link = &d->next;
        }
    }
    ReleaseSRWLockExclusive(&g_block_lock);
}

void mvk_block_free(void *base)
{
    if (base)
        NtGdiMimeVkFree(base);
}

/* frees the block once the host ran the call that stopped using it. */
void mvk_block_free_after(void *base, uint64_t serial)
{
    Deferred *d = HeapAlloc(GetProcessHeap(), 0, sizeof(*d));
    if (!d)
        return;
    d->base = base;
    d->serial = serial;
    AcquireSRWLockExclusive(&g_block_lock);
    d->next = g_deferred;
    g_deferred = d;
    ReleaseSRWLockExclusive(&g_block_lock);
}

/* ------------------------------------------------------------------ calls */

typedef struct Scratch {
    MvkEncoder enc;
    uint8_t *buffer;
    size_t size;
} Scratch;

static int grow(MvkEncoder *e, size_t n)
{
    Scratch *s = (Scratch *)e;
    size_t used = (size_t)(e->p - e->start);
    size_t want = s->size;
    while (want - used < n + 64)
        want *= 2;
    if (want > MVK_MAX_CALL)
        return 0;
    uint8_t *buffer = HeapAlloc(GetProcessHeap(), 0, want);
    if (!buffer)
        return 0;
    memcpy(buffer, s->buffer, used);
    HeapFree(GetProcessHeap(), 0, s->buffer);
    s->buffer = buffer;
    s->size = want;
    e->start = buffer;
    e->p = buffer + used;
    e->end = buffer + want;
    return 1;
}

static Scratch *scratch(void)
{
    Scratch *s = TlsGetValue(g_tls);
    if (!s) {
        s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
        if (!s)
            return nullptr;
        s->size = 64 << 10;
        s->buffer = HeapAlloc(GetProcessHeap(), 0, s->size);
        if (!s->buffer || !TlsSetValue(g_tls, s)) {
            if (s->buffer)
                HeapFree(GetProcessHeap(), 0, s->buffer);
            HeapFree(GetProcessHeap(), 0, s);
            return nullptr;
        }
    }
    return s;
}

MvkEncoder *mvk_call_begin(uint32_t op)
{
    if (!mvk_connect())
        return nullptr;
    Scratch *s = scratch();
    if (!s || !s->buffer)
        return nullptr;
    s->enc = (MvkEncoder){s->buffer, s->buffer, s->buffer + s->size, 0, nullptr, grow};
    MvkCallHeader *h = mvk_reserve(&s->enc, sizeof(MvkCallHeader), 8);
    h->op = op;
    return &s->enc;
}

/* waits for room in the ring, and wakes the host when it sleeps. */
static uint64_t submit(MvkEncoder *e, uint32_t reply, uint32_t reply_size)
{
    mvk_align(e, 8);
    if (e->overflow)
        return 0;
    uint32_t size = (uint32_t)(e->p - e->start);
    MvkCallHeader *h = (MvkCallHeader *)e->start;
    h->size = size;
    h->reply = reply;
    h->reply_size = reply_size;
    AcquireSRWLockExclusive(&g_ring_lock);
    uint64_t put = g_header->put;
    uint32_t at = (uint32_t)(put % MVK_RING_SIZE);
    uint64_t needed = size;
    if (MVK_RING_SIZE - at < size)
        needed += MVK_RING_SIZE - at;
    while (put + needed - __atomic_load_n(&g_header->get, __ATOMIC_ACQUIRE) > MVK_RING_SIZE) {
        if (mvk_lost()) {
            ReleaseSRWLockExclusive(&g_ring_lock);
            return 0;
        }
        if (__atomic_load_n(&g_header->host_idle, __ATOMIC_SEQ_CST))
            NtGdiMimeVkKick();
        YieldProcessor();
    }
    if (mvk_lost()) {
        ReleaseSRWLockExclusive(&g_ring_lock);
        return 0;
    }
    uint64_t serial = __atomic_load_n(&g_serial, __ATOMIC_RELAXED) + 1;
    if (!serial) {
        ReleaseSRWLockExclusive(&g_ring_lock);
        return 0;
    }
    h->serial = serial;
    if (MVK_RING_SIZE - at < size) {
        /* pad the end of the ring with a nop when one fits. */
        if (MVK_RING_SIZE - at >= sizeof(MvkCallHeader)) {
            MvkCallHeader nop = {MVK_OP_NOP, MVK_RING_SIZE - at, serial - 1, MVK_NO_REPLY, 0};
            memcpy(g_ring + at, &nop, sizeof(nop));
        }
        put += MVK_RING_SIZE - at;
        at = 0;
    }
    memcpy(g_ring + at, e->start, size);
    __atomic_store_n(&g_header->put, put + size, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_serial, serial, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&g_ring_lock);
    if (__atomic_load_n(&g_header->host_idle, __ATOMIC_SEQ_CST))
        NtGdiMimeVkKick();
    return serial;
}

BOOL mvk_call_end(MvkEncoder *e)
{
    if (!e)
        return FALSE;
    if (e->overflow) {
        mvk_log("vulkan: call too large for the ring");
        return FALSE;
    }
    if (!submit(e, MVK_NO_REPLY, 0))
        return FALSE;
    if (g_deferred)
        release_deferred();
    return TRUE;
}

uint64_t mvk_last_serial(void)
{
    return __atomic_load_n(&g_serial, __ATOMIC_ACQUIRE);
}

VkResult mvk_build_status(uint64_t before, uint64_t last)
{
    MvkHeader *h = __atomic_load_n(&g_header, __ATOMIC_ACQUIRE);
    if (!h)
        return last ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    if (__atomic_load_n(&h->lost, __ATOMIC_ACQUIRE))
        return VK_ERROR_DEVICE_LOST;
    if (__atomic_load_n(&h->done, __ATOMIC_ACQUIRE) < last)
        return VK_NOT_READY;
    uint64_t building = __atomic_load_n(&h->building, __ATOMIC_ACQUIRE);
    if (building && building <= last)
        return VK_NOT_READY;

    for (;;) {
        uint64_t seq = __atomic_load_n(&h->build_fail_seq, __ATOMIC_ACQUIRE);
        uint64_t floor = __atomic_load_n(&h->build_fail_floor, __ATOMIC_ACQUIRE);
        /* Once an entry has been evicted the ring stays full, even if seq wraps. */
        uint32_t count = !floor && seq < MVK_BUILD_FAIL_SLOTS ? (uint32_t)seq : MVK_BUILD_FAIL_SLOTS;
        VkResult result = before < floor ? VK_ERROR_UNKNOWN : VK_SUCCESS;
        for (uint32_t i = 0; i < count && result == VK_SUCCESS; i++) {
            uint64_t serial = __atomic_load_n(&h->build_fail_ring[i], __ATOMIC_ACQUIRE);
            if (serial > before && serial <= last)
                result = VK_ERROR_UNKNOWN;
        }
        if (__atomic_load_n(&h->lost, __ATOMIC_ACQUIRE))
            return VK_ERROR_DEVICE_LOST;
        /* A slot can be overwritten just before the host publishes the new sequence. */
        if (floor == __atomic_load_n(&h->build_fail_floor, __ATOMIC_ACQUIRE) &&
            seq == __atomic_load_n(&h->build_fail_seq, __ATOMIC_ACQUIRE))
            return result;
    }
}

void mvk_wait_serial(uint64_t serial)
{
    /* a short spin catches a quick reply without sleeping. */
    for (int i = 0; i < 16000; i++) {
        if (__atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) >= serial)
            return;
        YieldProcessor();
    }
    while (__atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) < serial && !g_header->lost)
        NtGdiMimeVkWait(serial, 0xFFFFFFFF);
}

/* how many watched semaphores the host saw reach their values. */
uint64_t mvk_events(void)
{
    return g_header ? __atomic_load_n(&g_header->events, __ATOMIC_ACQUIRE) : 0;
}

void mvk_wait_events_enter(void)
{
    if (g_header)
        __atomic_add_fetch(&g_header->wait_events, 1, __ATOMIC_SEQ_CST);
}

void mvk_wait_events_leave(void)
{
    if (g_header)
        __atomic_sub_fetch(&g_header->wait_events, 1, __ATOMIC_RELEASE);
}

/* Wait for either GPU progress or the D3D12 waiter's local registration event. */
NTSTATUS mvk_wait_events(uint64_t seen, ULONG timeout_ms, BOOL spin, HANDLE interrupt)
{
    /* a short spin catches work about to finish without sleeping. */
    for (int i = 0; i < (spin ? 20000 : 1); i++) {
        if (g_header->lost)
            return STATUS_DEVICE_REMOVED;
        if (__atomic_load_n(&g_header->events, __ATOMIC_ACQUIRE) != seen)
            return STATUS_SUCCESS;
        YieldProcessor();
    }
    ULONG ticks = timeout_ms == 0xFFFFFFFF ? 0xFFFFFFFF : timeout_ms > 0xFFFFFFFFu / 10000u
                                                                  ? 0xFFFFFFFFu
                                                                  : timeout_ms * 10000u;
    if (interrupt) {
        MvkEventWait request = {seen, (ULONG_PTR)interrupt};
        return NtGdiMimeVkWait(MVK_WAIT_WITH_EVENT | (ULONG_PTR)&request, ticks);
    }
    return NtGdiMimeVkWait(MVK_WAIT_EVENTS | seen, ticks);
}

#define RESULT_SLOTS 8
#define RESULT_SIZE 16u
#define MAIN_REPLY_SIZE (MVK_REPLY_SIZE - RESULT_SLOTS * RESULT_SIZE)

static volatile LONG g_results;
static MvkDecoder g_reply_decoder;
static volatile LONG g_d12_slots;

VKAPI_ATTR uint32_t VKAPI_CALL mvk_d12_reserve_slot(void)
{
    if (!g_header || mvk_lost())
        return MVK_D12_NO_SLOT;
    for (uint32_t i = 0; i < MVK_D12_SUBMIT_SLOTS; i++) {
        LONG bit = (LONG)(1u << i);
        if (!(InterlockedOr(&g_d12_slots, bit) & bit)) {
            __atomic_store_n(&g_header->d12_submit_status[i], VK_SUCCESS, __ATOMIC_RELEASE);
            return i;
        }
    }
    return MVK_D12_NO_SLOT;
}

VKAPI_ATTR void VKAPI_CALL mvk_d12_release_slot(uint32_t slot)
{
    if (slot >= MVK_D12_SUBMIT_SLOTS)
        return;
    /* A later owner must never inherit an error from work still in the ring. */
    mvk_wait_serial(mvk_last_serial());
    InterlockedAnd(&g_d12_slots, (LONG)~(1u << slot));
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_submit_status(uint32_t slot, VkBool32 drain)
{
    if (!g_header || mvk_lost() || slot >= MVK_D12_SUBMIT_SLOTS)
        return VK_ERROR_DEVICE_LOST;
    if (drain) {
        mvk_wait_serial(mvk_last_serial());
        if (mvk_lost())
            return VK_ERROR_DEVICE_LOST;
    }
    return (VkResult)__atomic_load_n(&g_header->d12_submit_status[slot], __ATOMIC_ACQUIRE);
}

/* A fixed-size result can complete without owning the general query buffer. */
VkResult mvk_call_result(MvkEncoder *e)
{
    if (!e)
        return VK_ERROR_DEVICE_LOST;
    if (e->overflow)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (unsigned i = 0; i < RESULT_SLOTS; i++) {
        LONG bit = 1L << i;
        if (InterlockedOr(&g_results, bit) & bit)
            continue;
        uint32_t offset = MAIN_REPLY_SIZE + i * RESULT_SIZE;
        uint32_t *reply = (uint32_t *)(g_reply + offset);
        reply[0] = 1;
        uint64_t serial = submit(e, offset, RESULT_SIZE);
        if (!serial) {
            InterlockedAnd(&g_results, ~bit);
            return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        mvk_wait_serial(serial);
        VkResult result = g_header->lost || reply[0] ? VK_ERROR_DEVICE_LOST : (VkResult)reply[2];
        InterlockedAnd(&g_results, ~bit);
        return result;
    }
    MvkDecoder *d = mvk_call_wait(e);
    VkResult result = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    mvk_call_done(d);
    return result;
}

/* there is one reply slot: a thread holds it from its query until it read the reply. */
MvkDecoder *mvk_call_wait(MvkEncoder *e)
{
    if (!e || e->overflow)
        return nullptr;
    AcquireSRWLockExclusive(&g_reply_lock);
    uint32_t pending = 1;
    memcpy(g_reply, &pending, sizeof(pending));
    uint64_t serial = submit(e, 0, MAIN_REPLY_SIZE);
    mvk_wait_serial(serial);
    uint32_t status = 1;
    memcpy(&status, g_reply, 4);
    if (!serial || g_header->lost || status != 0) {
        ReleaseSRWLockExclusive(&g_reply_lock);
        return nullptr;
    }
    g_reply_decoder = (MvkDecoder){g_reply, g_reply + 8, g_reply + MAIN_REPLY_SIZE, 0, nullptr, nullptr, 0, 0};
    return &g_reply_decoder;
}

void mvk_call_done(MvkDecoder *d)
{
    if (d)
        ReleaseSRWLockExclusive(&g_reply_lock);
}

/* ------------------------------------------------------------------ chains */

void mvk_put_chain(MvkEncoder *e, const void *next)
{
    const VkBaseInStructure *s = next;
    while (s && !mvk_struct_size(s->sType))
        s = s->pNext;
    if (!s) {
        mvk_put_u32(e, 0);
        return;
    }
    mvk_put_u32(e, (uint32_t)s->sType);
    mvk_put_chain_struct(e, s);
}

/* the sType of an output struct and the known sTypes of its chain, ending with 0. */
void mvk_put_out_shape(MvkEncoder *e, const VkBaseOutStructure *s)
{
    mvk_put_u32(e, (uint32_t)s->sType);
    for (const VkBaseOutStructure *n = s->pNext; n; n = n->pNext)
        if (mvk_struct_size(n->sType))
            mvk_put_u32(e, (uint32_t)n->sType);
    mvk_put_u32(e, 0);
}

/* the reply chain holds the known structs in the caller's order. */
void mvk_out_chain(MvkDecoder *d, void *next)
{
    uint32_t type = mvk_get_u32(d);
    if (!type)
        return;
    VkBaseOutStructure *s = next;
    while (s && (uint32_t)s->sType != type)
        s = s->pNext;
    if (!s) {
        d->error = 1;
        d->p = d->end;
        return;
    }
    mvk_out_chain_struct(d, s);
}

void mvk_skip_pointer(MvkDecoder *d)
{
    mvk_get_u32(d);
}

/* input struct decoders only run on the host. */
void *mvk_get_chain(MvkDecoder *d)
{
    return nullptr;
}

uint64_t mvk_get_handle(MvkDecoder *d, int dispatchable)
{
    return mvk_get_u64(d);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    /* Commands are copied into the ring. No submitted command retains the
     * encoder's heap memory. The host owns GPU teardown in VkFreeProcess. */
    if (reason == DLL_THREAD_DETACH && __atomic_load_n(&g_header, __ATOMIC_ACQUIRE)) {
        Scratch *s = TlsGetValue(g_tls);
        if (s) {
            TlsSetValue(g_tls, nullptr);
            HeapFree(GetProcessHeap(), 0, s->buffer);
            HeapFree(GetProcessHeap(), 0, s);
        }
    }
    return TRUE;
}

volatile uint64_t *mvk_mirrors(void) { return g_header ? g_header->mirror : nullptr; }
volatile uint64_t *mvk_mirror_wake(void) { return g_header ? g_header->mirror_wake : nullptr; }

uint64_t mvk_done_serial(void)
{
    return g_header ? __atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) : 0;
}

BOOL mvk_lost(void)
{
    return g_header && g_header->lost;
}
