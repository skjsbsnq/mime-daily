/*
 * Vulkan wire protocol shared by guest vulkan-1.dll and the host. each process has a contiguous guest-memory
 * connection with a header, call ring and reply space, accessed directly by the host. calls run in ring
 * order. guest-assigned object ids mean creations never wait for the host; queries wait for replies. command
 * buffers are transferred as complete streams when ended.
 *
 * items use natural alignment: scalars at their width, handles as 64-bit ids, structs member by member,
 * pointed data after a presence word. pNext chains use sType tags and end with zero sType.
 */
#ifndef MIME_MVK_WIRE_H
#define MIME_MVK_WIRE_H

#include <stddef.h>
#include <stdint.h>
#ifdef _WIN32
/* the guest is freestanding: its runtime has these. */
void *(memcpy)(void *dst, const void *src, size_t n);
void *(memset)(void *dst, int c, size_t n);
size_t strlen(const char *s);
#else
#include <string.h>
#endif

/* the guest implements the API, the host calls its driver through tables. */
#ifndef MVK_GUEST
#define VK_NO_PROTOTYPES 1
#endif
#include <vulkan/vulkan_core.h>

#define MVK_CONNECTION_SIZE (32u << 20) /* the header, the call ring, then reply space. */
#define MVK_HEADER_SIZE 4096u
#define MVK_RING_OFFSET MVK_HEADER_SIZE
#define MVK_RING_SIZE (16u << 20)
#define MVK_REPLY_OFFSET (MVK_RING_OFFSET + MVK_RING_SIZE)
#define MVK_REPLY_SIZE (MVK_CONNECTION_SIZE - MVK_REPLY_OFFSET)
#define MVK_MAX_CALL (MVK_RING_SIZE / 2)

#define MVK_MIRRORS 384
#define MVK_MIRROR_WORDS ((MVK_MIRRORS + 63) / 64)
/* set on the slot of MVK_OP_MIRROR_SEMAPHORE for internal queue fence timelines watched lazily. */
#define MVK_MIRROR_LAZY 0x80000000u
#define MVK_D12_SUBMIT_SLOTS 32u
#define MVK_D12_NO_SLOT UINT32_MAX
#define MVK_BUILD_FAIL_SLOTS 64u

typedef struct MvkHeader {
    /* written by the guest. */
    volatile uint64_t put;         /* bytes written to the ring since creation. */
    volatile uint64_t wait_serial; /* a thread sleeps until done reaches this, 0 when none. */
    volatile uint32_t wait_events; /* threads sleeping on mirrored semaphore progress. */
    uint32_t guest_pad_lo;
    uint64_t guest_pad[5];
    /* written by the host. */
    volatile uint64_t get;         /* bytes run. */
    volatile uint64_t done;        /* serial of the last call run. */
    volatile uint32_t host_idle;   /* the host sleeps until kicked. */
    volatile uint32_t lost;        /* the host stopped running this connection after an error. */
    volatile uint64_t events;      /* counts the watched semaphores that reached their values. */
    uint64_t host_pad[4];
    /* mirrored timeline values advance with the host and never run ahead. */
    volatile uint64_t mirror[MVK_MIRRORS];
    /* One first-failure result per D3D12 device, written before acknowledging a submission. */
    volatile int32_t d12_submit_status[MVK_D12_SUBMIT_SLOTS];
    /* One-shot requests for an event on the next advance of a selected mirror. */
    volatile uint64_t mirror_wake[MVK_MIRROR_WORDS];
    /* asynchronous shader and pipeline compilation progress, appended after the frozen prefix. */
    volatile uint64_t building;
    volatile uint64_t build_failed;     /* highest failed serial, retained for older readers. */
    volatile uint64_t build_fail_seq;   /* number of failures published in completion order. */
    volatile uint64_t build_fail_floor; /* highest evicted serial, independent of completion order. */
    volatile uint64_t build_fail_ring[MVK_BUILD_FAIL_SLOTS];
} MvkHeader;

_Static_assert(offsetof(MvkHeader, put) == 0, "MvkHeader put offset");
_Static_assert(offsetof(MvkHeader, wait_serial) == 8, "MvkHeader wait serial offset");
_Static_assert(offsetof(MvkHeader, get) == 64, "MvkHeader get offset");
_Static_assert(offsetof(MvkHeader, done) == 72, "MvkHeader done offset");
_Static_assert(offsetof(MvkHeader, mirror) == 128, "MvkHeader mirror offset");
_Static_assert(offsetof(MvkHeader, d12_submit_status) == 3200, "MvkHeader D12 status offset");
_Static_assert(offsetof(MvkHeader, mirror_wake) == 3328, "MvkHeader wake offset");
_Static_assert(offsetof(MvkHeader, building) == 3376, "MvkHeader building offset");
_Static_assert(offsetof(MvkHeader, build_failed) == 3384, "MvkHeader build failure offset");
_Static_assert(offsetof(MvkHeader, build_failed) + sizeof(uint64_t) <= MVK_HEADER_SIZE, "build failure fits");
_Static_assert(offsetof(MvkHeader, build_fail_seq) == 3392, "MvkHeader failure sequence offset");
_Static_assert(offsetof(MvkHeader, build_fail_floor) == 3400, "MvkHeader failure floor offset");
_Static_assert(offsetof(MvkHeader, build_fail_ring) == 3408, "MvkHeader failure ring offset");
_Static_assert(sizeof(MvkHeader) <= MVK_HEADER_SIZE, "the header fits its page");

/* NtGdiMimeVkWait with this serial bit waits for events to differ from the remaining bits. */
#define MVK_WAIT_EVENTS (1ull << 63)
/* Both bits set pass a user pointer to MvkEventWait, with the same timeout argument. */
#define MVK_WAIT_WITH_EVENT (MVK_WAIT_EVENTS | (1ull << 62))

/* Low bit of a page-aligned NtGdiMimeVkAlloc size. */
#define MVK_BLOCK_VRAM 1u
typedef struct MvkEventWait {
    uint64_t seen;
    uint64_t interrupt;
} MvkEventWait;

/*
 * calls contain a header followed by arguments. serial counts calls; reply_offset locates any expected result
 * in reply space.
 */
typedef struct MvkCallHeader {
    uint32_t op;
    uint32_t size;      /* bytes, header included, multiple of 8. */
    uint64_t serial;
    uint32_t reply;     /* offset in the reply space, or MVK_NO_REPLY. */
    uint32_t reply_size;
} MvkCallHeader;

#define MVK_CHECKED_BIND_SPARSE "vkMimeQueueBindSparseChecked"
#define MVK_CHECKED_SUBMIT2 "vkMimeQueueSubmit2Checked"
#define MVK_D3D11_WAIT_PRESENT_SERIAL "vkMimeD3D11WaitPresentSerial"
#define MVK_BOOT_ADAPTER_INDEX "vkMimeBootAdapterIndex"
#define MVK_D12_RESERVE_SLOT "vkMimeD3D12ReserveSubmitSlot"
#define MVK_D12_RELEASE_SLOT "vkMimeD3D12ReleaseSubmitSlot"
#define MVK_D12_SUBMIT_STATUS "vkMimeD3D12SubmitStatus"
#define MVK_D12_SUBMIT2 "vkMimeD3D12QueueSubmit2"
#define MVK_D12_PRESENT "vkMimeD3D12QueuePresent"
#define MVK_D12_WAIT_SEMAPHORES "vkMimeD3D12WaitSemaphores"

#define MVK_NO_REPLY 0xFFFFFFFFu

/* handwritten protocol operations start here. */
enum {
    MVK_OP_HAND = 0x10000,
    MVK_OP_NOP = MVK_OP_HAND,       /* padding to the end of the ring. */
    MVK_OP_CREATE_INSTANCE,
    MVK_OP_DESTROY_INSTANCE,
    MVK_OP_INSTANCE_EXTENSIONS,
    MVK_OP_PHYSICAL_DEVICES,
    MVK_OP_DEVICE_EXTENSIONS,
    MVK_OP_CREATE_DEVICE,
    MVK_OP_DESTROY_DEVICE,
    MVK_OP_GET_QUEUE,
    MVK_OP_ALLOCATE_MEMORY,
    MVK_OP_FREE_MEMORY,
    MVK_OP_ALLOCATE_COMMAND_BUFFERS,
    MVK_OP_FREE_COMMAND_BUFFERS,
    MVK_OP_RECORD,                  /* a command buffer's commands, from its stream. */
    MVK_OP_RESET_COMMAND_BUFFER,
    MVK_OP_RESET_COMMAND_POOL,
    MVK_OP_DESTROY_COMMAND_POOL,
    MVK_OP_QUEUE_SUBMIT,
    MVK_OP_QUEUE_SUBMIT2,
    MVK_OP_QUEUE_WAIT_IDLE,
    MVK_OP_DEVICE_WAIT_IDLE,
    MVK_OP_CREATE_FENCE,
    MVK_OP_DESTROY_FENCE,
    MVK_OP_WAIT_FENCES,
    MVK_OP_FENCE_STATUS,
    MVK_OP_RESET_FENCES,
    MVK_OP_CREATE_SEMAPHORE,
    MVK_OP_DESTROY_SEMAPHORE,
    MVK_OP_WAIT_SEMAPHORES,
    MVK_OP_SEMAPHORE_VALUE,
    MVK_OP_SIGNAL_SEMAPHORE,
    MVK_OP_CREATE_EVENT,
    MVK_OP_DESTROY_EVENT,
    MVK_OP_EVENT_STATUS,
    MVK_OP_SET_EVENT,
    MVK_OP_RESET_EVENT,
    MVK_OP_CREATE_DESCRIPTOR_POOL,
    MVK_OP_DESTROY_DESCRIPTOR_POOL,
    MVK_OP_RESET_DESCRIPTOR_POOL,
    MVK_OP_ALLOCATE_DESCRIPTOR_SETS,
    MVK_OP_FREE_DESCRIPTOR_SETS,
    MVK_OP_QUERY_POOL_RESULTS,
    MVK_OP_QUEUE_BIND_SPARSE,
    MVK_OP_CREATE_SWAPCHAIN,
    MVK_OP_DESTROY_SWAPCHAIN,
    MVK_OP_ACQUIRE_IMAGE,
    MVK_OP_PRESENT,
    MVK_OP_GET_DESCRIPTOR,
    MVK_OP_WATCH_SEMAPHORES,        /* timeline values counted in events when reached. */
    MVK_OP_MIRROR_SEMAPHORE,        /* timeline semaphore mirrored into a header slot. */
    MVK_OP_VIDEO_CAPS,              /* the decoding profiles of the GPU, see mvk_video.h. */
    MVK_OP_VIDEO_CREATE,            /* a decoder session. */
    MVK_OP_VIDEO_DESTROY,
    MVK_OP_VIDEO_DECODE,            /* a picture, from DXVA buffers. */
    MVK_OP_SHARE_EXPORT_MEMORY,     /* device memory retained for other processes under a shared object id. */
    MVK_OP_SHARE_IMPORT_MEMORY,     /* shared object memory imported into this device. */
    MVK_OP_SHARE_EXPORT_SEMAPHORE,  /* a timeline semaphore, kept for other processes. */
    MVK_OP_SHARE_IMPORT_SEMAPHORE,  /* shared semaphore payload imported into this device. */
    MVK_OP_HDR_METADATA,            /* the mastering display a swapchain's frames were made for. */
    MVK_OP_D12_CREATE_GRAPHICS_PIPELINE, /* host-side DXIL->SPIR-V + GPL graphics pipeline creation. */
    MVK_OP_D12_CREATE_COMPUTE_PIPELINE,  /* host-side DXIL->SPIR-V compute pipeline creation. */
    MVK_OP_D12_SUBMIT2,
    MVK_OP_D12_PRESENT,
    MVK_OP_WRITE_DESCRIPTORS = 0x10040,
    MVK_OP_HAND_END,
};

_Static_assert(MVK_OP_WRITE_DESCRIPTORS != MVK_OP_D12_SUBMIT2, "descriptor opcode collides with D12 submit");
_Static_assert(MVK_OP_WRITE_DESCRIPTORS != MVK_OP_D12_PRESENT, "descriptor opcode collides with D12 present");

#define MVK_DESCRIPTOR_BATCH 64u

/* the stream of a command buffer: chunks of guest memory linked by guest physical address. */
#define MVK_STREAM_CHUNK (64u << 10)
#define MVK_RECORD_PARALLEL_BIT (1ull << 63)
#define MVK_CHUNK_SPANNED 1u
typedef struct MvkStreamChunk {
    uint64_t next_pa; /* 0 at the end. */
    uint32_t used;    /* bytes of commands after this header. */
    uint32_t pad;
} MvkStreamChunk;

/* stream command opcode and byte size, including this header, aligned to 8 bytes. */
typedef struct MvkStreamCommand {
    uint32_t op;
    uint32_t size;
} MvkStreamCommand;

/* ------------------------------------------------------------------ items. */

typedef struct MvkEncoder {
    uint8_t *start, *p, *end;
    int overflow;
    void *owner; /* the side's own context. */
    /* makes room for n more bytes, for encoders over memory that can grow. */
    int (*grow)(struct MvkEncoder *e, size_t n);
} MvkEncoder;

typedef struct MvkDecoder {
    const uint8_t *start, *p, *end;
    int error;
    void *owner;
    /* arena for decoded pointed data, reset after each call. */
    uint8_t *arena;
    size_t arena_used, arena_size;
} MvkDecoder;

/* fixed sizes inline even where the runtime is built without builtins. */
#if defined(__GNUC__) || defined(__clang__)
#define MVK_COPY __builtin_memcpy
#define MVK_NOINLINE __attribute__((noinline))
#else
#define MVK_COPY memcpy
#define MVK_NOINLINE
#endif

static inline MVK_NOINLINE void mvk_align_slow(MvkEncoder *e, size_t a)
{
    size_t pad = (size_t)(-(uintptr_t)(e->p - e->start)) & (a - 1);
    if ((size_t)(e->end - e->p) < pad && e->grow)
        e->grow(e, pad);
    if ((size_t)(e->end - e->p) < pad) {
        e->overflow = 1;
        e->p = e->end;
        return;
    }
    for (size_t i = 0; i < pad; i++)
        e->p[i] = 0;
    e->p += pad;
}

static inline void mvk_align(MvkEncoder *e, size_t a)
{
    if (__builtin_expect(((uintptr_t)(e->p - e->start) & (a - 1)) == 0, 1))
        return;
    mvk_align_slow(e, a);
}

static inline MVK_NOINLINE void *mvk_reserve_slow(MvkEncoder *e, size_t n, size_t a)
{
    mvk_align_slow(e, a);
    if ((size_t)(e->end - e->p) < n && e->grow)
        e->grow(e, n);
    if ((size_t)(e->end - e->p) < n) {
        e->overflow = 1;
        return nullptr;
    }
    void *at = e->p;
    e->p += n;
    return at;
}

static inline void *mvk_reserve(MvkEncoder *e, size_t n, size_t a)
{
    if (__builtin_expect((((uintptr_t)(e->p - e->start) & (a - 1)) == 0) && (size_t)(e->end - e->p) >= n, 1)) {
        void *at = e->p;
        e->p += n;
        return at;
    }
    return mvk_reserve_slow(e, n, a);
}

static inline void mvk_put_u8(MvkEncoder *e, uint8_t v)
{
    if (__builtin_expect(e->p < e->end, 1)) {
        *e->p++ = v;
        return;
    }
    uint8_t *at = mvk_reserve_slow(e, 1, 1);
    if (at)
        *at = v;
}

static inline void mvk_put_u16(MvkEncoder *e, uint16_t v)
{
    if (__builtin_expect((((uintptr_t)(e->p - e->start) & 1u) == 0) && (size_t)(e->end - e->p) >= 2u, 1)) {
        MVK_COPY(e->p, &v, 2);
        e->p += 2;
        return;
    }
    void *at = mvk_reserve_slow(e, 2, 2);
    if (at)
        MVK_COPY(at, &v, 2);
}

static inline void mvk_put_u32(MvkEncoder *e, uint32_t v)
{
    if (__builtin_expect((((uintptr_t)(e->p - e->start) & 3u) == 0) && (size_t)(e->end - e->p) >= 4u, 1)) {
        MVK_COPY(e->p, &v, 4);
        e->p += 4;
        return;
    }
    void *at = mvk_reserve_slow(e, 4, 4);
    if (at)
        MVK_COPY(at, &v, 4);
}

static inline void mvk_put_u64(MvkEncoder *e, uint64_t v)
{
    size_t off = (size_t)(e->p - e->start) & 7u;
    if (__builtin_expect((off == 0 || off == 4u) && (size_t)(e->end - e->p) >= 12u, 1)) {
        if (off) {
            uint32_t z = 0;
            MVK_COPY(e->p, &z, 4);
            e->p += 4;
        }
        MVK_COPY(e->p, &v, 8);
        e->p += 8;
        return;
    }
    void *at = mvk_reserve_slow(e, 8, 8);
    if (at)
        MVK_COPY(at, &v, 8);
}

static inline MVK_NOINLINE void mvk_put_bytes_slow(MvkEncoder *e, const void *data, size_t n)
{
    void *at = mvk_reserve_slow(e, n, 4);
    if (at && n)
        MVK_COPY(at, data, n);
}

static inline void mvk_put_bytes(MvkEncoder *e, const void *data, size_t n)
{
    if (__builtin_expect((((uintptr_t)(e->p - e->start) & 3u) == 0) && (size_t)(e->end - e->p) >= n, 1)) {
        if (n)
            MVK_COPY(e->p, data, n);
        e->p += n;
        return;
    }
    mvk_put_bytes_slow(e, data, n);
}

/* bytes of a known length, NULL as an all ones length. */
static inline void mvk_put_blob(MvkEncoder *e, const void *data, size_t n)
{
    mvk_put_u64(e, data ? (uint64_t)n : ~0ull);
    if (data)
        mvk_put_bytes(e, data, n);
}

static inline MVK_NOINLINE void mvk_put_string(MvkEncoder *e, const char *s)
{
    if (!s) {
        mvk_put_u32(e, 0xFFFFFFFFu);
        return;
    }
    uint32_t n = (uint32_t)strlen(s);
    mvk_put_u32(e, n);
    mvk_put_bytes(e, s, n + 1);
}

static inline void mvk_put_handle(MvkEncoder *e, int dispatchable, uint64_t id)
{
    (void)dispatchable;
    mvk_put_u64(e, id);
}

static inline uint32_t mvk_f32_bits(float f)
{
    uint32_t v;
    MVK_COPY(&v, &f, 4);
    return v;
}

static inline uint64_t mvk_f64_bits(double f)
{
    uint64_t v;
    MVK_COPY(&v, &f, 8);
    return v;
}

static inline float mvk_bits_f32(uint32_t v)
{
    float f;
    MVK_COPY(&f, &v, 4);
    return f;
}

static inline double mvk_bits_f64(uint64_t v)
{
    double f;
    MVK_COPY(&f, &v, 8);
    return f;
}

static inline MVK_NOINLINE const void *mvk_take_slow(MvkDecoder *d, size_t n, size_t a)
{
    size_t pad = (size_t)(-(uintptr_t)(d->p - d->start)) & (a - 1);
    if ((size_t)(d->end - d->p) < pad + n) {
        d->error = 1;
        d->p = d->end;
        return nullptr;
    }
    d->p += pad;
    const void *at = d->p;
    d->p += n;
    return at;
}

static inline const void *mvk_take(MvkDecoder *d, size_t n, size_t a)
{
    if (__builtin_expect((((uintptr_t)(d->p - d->start) & (a - 1)) == 0) && (size_t)(d->end - d->p) >= n, 1)) {
        const void *at = d->p;
        d->p += n;
        return at;
    }
    return mvk_take_slow(d, n, a);
}

static inline uint8_t mvk_get_u8(MvkDecoder *d)
{
    if (__builtin_expect(d->p < d->end, 1))
        return *d->p++;
    const uint8_t *at = mvk_take_slow(d, 1, 1);
    return at ? *at : 0;
}

static inline uint16_t mvk_get_u16(MvkDecoder *d)
{
    uint16_t v = 0;
    if (__builtin_expect((((uintptr_t)(d->p - d->start) & 1u) == 0) && (size_t)(d->end - d->p) >= 2u, 1)) {
        MVK_COPY(&v, d->p, 2);
        d->p += 2;
        return v;
    }
    const void *at = mvk_take_slow(d, 2, 2);
    if (at)
        MVK_COPY(&v, at, 2);
    return v;
}

static inline uint32_t mvk_get_u32(MvkDecoder *d)
{
    uint32_t v = 0;
    if (__builtin_expect((((uintptr_t)(d->p - d->start) & 3u) == 0) && (size_t)(d->end - d->p) >= 4u, 1)) {
        MVK_COPY(&v, d->p, 4);
        d->p += 4;
        return v;
    }
    const void *at = mvk_take_slow(d, 4, 4);
    if (at)
        MVK_COPY(&v, at, 4);
    return v;
}

static inline uint64_t mvk_get_u64(MvkDecoder *d)
{
    uint64_t v = 0;
    size_t off = (size_t)(d->p - d->start) & 7u;
    if (__builtin_expect((off == 0 || off == 4u) && (size_t)(d->end - d->p) >= 12u, 1)) {
        if (off)
            d->p += 4;
        MVK_COPY(&v, d->p, 8);
        d->p += 8;
        return v;
    }
    const void *at = mvk_take_slow(d, 8, 8);
    if (at)
        MVK_COPY(&v, at, 8);
    return v;
}

static inline MVK_NOINLINE void mvk_get_bytes_slow(MvkDecoder *d, void *out, size_t n)
{
    const void *at = mvk_take_slow(d, n, 4);
    if (at && n)
        MVK_COPY(out, at, n);
    else if (n)
        memset(out, 0, n);
}

static inline void mvk_get_bytes(MvkDecoder *d, void *out, size_t n)
{
    if (__builtin_expect((((uintptr_t)(d->p - d->start) & 3u) == 0) && (size_t)(d->end - d->p) >= n, 1)) {
        if (n)
            MVK_COPY(out, d->p, n);
        d->p += n;
        return;
    }
    mvk_get_bytes_slow(d, out, n);
}

static inline MVK_NOINLINE void *mvk_alloc(MvkDecoder *d, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!n)
        n = 16;
    if (d->arena_size - d->arena_used < n) {
        d->error = 1;
        static uint8_t scratch[64] __attribute__((aligned(16)));
        memset(scratch, 0, sizeof(scratch));
        return n <= sizeof(scratch) ? scratch : nullptr;
    }
    void *p = d->arena + d->arena_used;
    d->arena_used += n;
    memset(p, 0, n);
    return p;
}

/* a string, pointing into the call itself. */
static inline MVK_NOINLINE const char *mvk_get_string(MvkDecoder *d)
{
    uint32_t n = mvk_get_u32(d);
    if (n == 0xFFFFFFFFu)
        return nullptr;
    const char *s = mvk_take(d, (size_t)n + 1, 4);
    if (!s || s[n] != 0) {
        d->error = 1;
        return "";
    }
    return s;
}

static inline const void *mvk_get_blob(MvkDecoder *d, size_t *size)
{
    uint64_t n = mvk_get_u64(d);
    if (__builtin_expect(n == ~0ull, 0)) {
        if (size)
            *size = 0;
        return nullptr;
    }
    if (size)
        *size = (size_t)n;
    return mvk_take(d, (size_t)n, 4);
}

#endif
