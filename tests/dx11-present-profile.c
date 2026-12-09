/* Standalone host test for the production guest timing, wire trailer and
 * host retention helpers. Windows calls and driver timing are simulated. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mime/mvk_wsi_trace.h>

typedef uint32_t UINT, DWORD;
typedef int BOOL, HRESULT;
/* Single-thread lock stub checks that publication balances lock ownership. */
typedef struct { bool held; } SRWLOCK;
static void AcquireSRWLockExclusive(SRWLOCK *lock) { assert(!lock->held); lock->held = true; }
static void ReleaseSRWLockExclusive(SRWLOCK *lock) { assert(lock->held); lock->held = false; }
typedef unsigned long long UINT64;
typedef long long LONG64;
typedef struct { LONG64 QuadPart; } LARGE_INTEGER;
typedef struct { VkDevice device; PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr; } D3dVk;
#define FALSE 0
#define TRUE 1
#define HEAP_ZERO_MEMORY 8

static const char *environment;
static DWORD error = 123;
static uint64_t clock_tick, clock_reads, allocs, lookups;
static bool emit, fail_alloc;

static void *trace_alloc(size_t bytes) { return fail_alloc ? nullptr : malloc(bytes); }
static DWORD GetLastError(void) { return error; }
static void SetLastError(DWORD value) { error = value; }
static DWORD GetCurrentProcessId(void) { return 42; }
static DWORD GetEnvironmentVariableA(const char *name, char *value, DWORD capacity)
{
    assert(!strcmp(name, "MIME_D3D11_PRESENT_PROFILE"));
    if (!environment) {
        error = 203;
        return 0;
    }
    size_t n = strlen(environment);
    if (n >= capacity)
        return (DWORD)n + 1;
    memcpy(value, environment, n + 1);
    return (DWORD)n;
}
static void *GetProcessHeap(void) { return nullptr; }
static void *HeapAlloc(void *heap, DWORD flags, size_t bytes)
{
    assert(!heap && flags == HEAP_ZERO_MEMORY);
    allocs++;
    return fail_alloc ? nullptr : calloc(1, bytes);
}
static void HeapFree(void *heap, DWORD flags, void *ptr)
{
    assert(!heap && !flags);
    free(ptr);
}
static LONG64 InterlockedIncrement64(volatile LONG64 *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static BOOL QueryPerformanceCounter(LARGE_INTEGER *out)
{
    clock_reads++;
    out->QuadPart = (LONG64)(clock_tick += 10);
    return TRUE;
}
static BOOL QueryPerformanceFrequency(LARGE_INTEGER *out) { out->QuadPart = 1000000; return TRUE; }
static PFN_vkVoidFunction VKAPI_CALL mock_proc(VkDevice device, const char *name)
{
    assert(device == VK_NULL_HANDLE);
    assert(!strcmp(name, MVK_WSI_TRACED_ACQUIRE) || !strcmp(name, MVK_WSI_TRACED_PRESENT));
    lookups++;
    return nullptr;
}
static void D3dLog(const char *fmt, ...)
{
    char text[160];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    assert(n >= 0 && (size_t)n < sizeof(text) - 1);
    if (emit) puts(text);
}
static void mime_info(const char *fmt, ...)
{
    if (!emit) return;
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    putchar('\n');
}
static uint64_t mime_now_ns(void) { return 1000; }

#include "../guest/d3d11/present_profile.h"
#define malloc trace_alloc
#include "../host/vulkan/host_profile.h"
#undef malloc

static void trailer(bool present)
{
    uint8_t bytes[256] = {};
    MvkEncoder e = {.start = bytes, .p = bytes + sizeof(MvkCallHeader), .end = bytes + sizeof(bytes)};
    uint64_t key = UINT64_C(0xfedcba0198765432);
    mvk_put_u64(&e, 1);
    mvk_put_u32(&e, 2);
    mvk_put_u64(&e, 3);
    if (present) {
        mvk_put_u64(&e, 4);
        mvk_put_u32(&e, 1);
        mvk_put_u64(&e, 5);
        for (unsigned i = 0; i < 13; i++) mvk_put_u32(&e, i);
    } else {
        mvk_put_u64(&e, 4);
    }
    uint8_t *body_end = e.p;
    mvk_wsi_put_trace(&e, 0);
    assert(e.p == body_end);
    uint8_t *limit = e.end;
    e.end = body_end + 15;
    mvk_wsi_put_trace(&e, key);
    assert(e.p == body_end && !e.overflow);
    e.end = limit;
    mvk_wsi_put_trace(&e, key);
    mvk_align(&e, 8);
    assert(!e.overflow);
    MvkDecoder d = {.start = bytes + sizeof(MvkCallHeader), .p = body_end, .end = e.p};
    assert(mvk_wsi_get_trace(&d) == key && !d.error && d.p == body_end);
    for (const uint8_t *end = d.p; end < e.p; end++) {
        d.end = end;
        assert(!mvk_wsi_get_trace(&d) && !d.error && d.p == body_end);
    }
    d.end = e.p + 1;
    assert(!mvk_wsi_get_trace(&d) && !d.error);
    d.end = e.p;
    e.p[-9] ^= 1;
    assert(!mvk_wsi_get_trace(&d) && !d.error);
    e.p[-9] ^= 1;
    d.error = 1;
    assert(!mvk_wsi_get_trace(&d) && d.error == 1);
}

static void guest_samples(void)
{
    D3dVk vk = {.vkGetDeviceProcAddr = mock_proc};
    const char *disabled[] = {nullptr, "", "0", "-1", "4097", "17abc", "9999999999999999999999999999999"};
    for (unsigned i = 0; i < sizeof(disabled) / sizeof(disabled[0]); i++) {
        environment = disabled[i];
        assert(!D11PresentProfileCreate(&vk));
        assert(error == 123 && !clock_reads);
    }
    assert(!allocs && !lookups);
    environment = "17";
    fail_alloc = true;
    assert(!D11PresentProfileCreate(&vk) && !lookups);
    fail_alloc = false;
    D11PresentProfile *p = D11PresentProfileCreate(&vk);
    assert(p && p->period == 17 && p->frequency == 1000000 && lookups == 2);
    for (unsigned i = 1; i <= 100; i++) {
        D11PresentSample r;
        uint64_t reads = clock_reads;
        if (D11PresentBegin(p, &r, 1, 0)) {
            assert((i - 1) % 17 == 0 && r.call == i && (r.key >> 32) == 42);
            for (enum D11PresentStage stage = D11P_PRELUDE; stage < D11P_STAGE_COUNT; stage++)
                D11PresentNext(&r, stage);
            D11PresentEnd(&r, 0);
            assert(p->samples == (i - 1) / 17);
            D11PresentPublish(p, &r);
            assert(r.total == 10 * D11P_STAGE_COUNT && r.mask == (1u << D11P_STAGE_COUNT) - 1);
            for (unsigned j = 0; j < D11P_STAGE_COUNT; j++) assert(r.ticks[j] == 10);
        } else {
            assert((i - 1) % 17 && clock_reads == reads);
        }
    }
    assert(p->calls == 100 && p->samples == 6);
    D11PresentProfileDestroy(p, &vk);
    environment = "1";
    p = D11PresentProfileCreate(&vk);
    assert(p);
    for (unsigned i = 1; i <= D11P_ROWS + 3; i++) {
        D11PresentSample r;
        assert(D11PresentBegin(p, &r, 1, 0));
        D11PresentEnd(&r, -1);
        assert(p->samples == i - 1);
        D11PresentPublish(p, &r);
    }
    assert(p->samples == D11P_ROWS + 3 && p->rows[3].call == 4 && p->rows[2].call == D11P_ROWS + 3);
    D11PresentProfileDestroy(p, &vk);
}

static void host_ring(void)
{
    unsetenv("MIME_VK_HOST_PROFILE");
    assert(!MhpCreate());
    setenv("MIME_VK_HOST_PROFILE", "1", 1);
    MimeHostProfile *p = MhpCreate();
    assert(p && !p->d11.rows);
    for (unsigned i = 1; i <= MHP_D11_ROWS + 9; i++)
        MhpD11Record(p, &(MhpD11Row){.key = i});
    assert(p->d11.rows && p->d11.seen == MHP_D11_ROWS + 9);
    assert(p->d11.rows[9].key == 10 && p->d11.rows[8].key == MHP_D11_ROWS + 9);
    assert(!p->trace_seen);
    MhpDestroy(p, 1);
    fail_alloc = true;
    p = MhpCreate();
    assert(p);
    MhpD11Record(p, &(MhpD11Row){.key = 1});
    fail_alloc = false;
    MhpD11Record(p, &(MhpD11Row){.key = 2});
    assert(!p->d11.rows && p->d11.seen == 2);
    MhpDestroy(p, 2);
}

static void fixture(void)
{
    D3dVk vk = {.vkGetDeviceProcAddr = mock_proc};
    D11PresentProfile *guest = D11PresentProfileCreate(&vk);
    MimeHostProfile *host = MhpCreate();
    assert(guest && host);
    D11PresentSample row;
    assert(D11PresentBegin(guest, &row, 1, 0));
    for (enum D11PresentStage stage = D11P_PRELUDE; stage < D11P_STAGE_COUNT; stage++)
        D11PresentNext(&row, stage);
    row.submit_serial = 9;
    row.latency_target = 5;
    row.latency = 3;
    D11PresentEnd(&row, 0);
    D11PresentPublish(guest, &row);
    uint64_t key = row.key;
    assert(D11PresentBegin(guest, &row, 1, 1));
    D11PresentNext(&row, D11P_PRELUDE);
    D11PresentEnd(&row, 0);
    D11PresentPublish(guest, &row);
    MhpD11Record(host, &(MhpD11Row){.span = MHP_D11_ACQUIRE, .key = key, .swapchain = 2, .index = 1,
                                   .at_ns = 100, .total_ns = 500, .acquire = {.queued_ns = 7}});
    MhpD11Record(host, &(MhpD11Row){.span = MHP_D11_NATIVE, .key = key, .swapchain = 2, .index = 1,
                                   .at_ns = 1000, .total_ns = 500, .native = {.present_ns = 220, .presents = 1}});
    MhpD11Record(host, &(MhpD11Row){.span = MHP_D11_JOB, .key = key, .swapchain = 2, .index = 1,
                                   .at_ns = 900, .total_ns = 700, .job = {.depth = 3, .age_ns = 83, .async = true}});
    emit = true;
    D11PresentProfileDestroy(guest, &vk);
    MhpDestroy(host, 7);
}

int main(void)
{
    trailer(false);
    trailer(true);
    guest_samples();
    host_ring();
    fixture();
    puts("DX11 Present probe helper contracts PASS");
}
