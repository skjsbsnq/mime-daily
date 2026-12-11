/*
 * shared direct3d resources and fences: the kernel objects behind the nt handles CreateSharedHandle returns, and the
 * services in win32k's gfxshare.c that create, open and synchronize them.
 *
 * an object is a shared resource, type DxgkSharedResource, or a sync object, DxgkSharedSyncObject. it names by id
 * the memory or semaphore the host keeps for other processes, and carries the creator's description of the
 * resource, from which an opening device builds its own object. a resource can also be a keyed mutex, taken with
 * one key and released with another.
 *
 * the services take one structure with explicit sizes, so 32-bit processes pass theirs unchanged.
 */
#ifndef MIME_GFXSHARE_H
#define MIME_GFXSHARE_H

#include <mime/win32/winbase.h>

#define MIME_GFXSHARE_RESOURCE 1
#define MIME_GFXSHARE_SYNC 2

/* maximum size of the creator's object description. */
#define MIME_GFXSHARE_MAX_DATA 256

/* services of NtGdiMimeGfxShare. */
#define MIME_GFXSHARE_CREATE 1     /* a new object: kind, data, flags, name; returns handle and id */
#define MIME_GFXSHARE_OPEN 2       /* describes the object of a handle: kind, data, size, flags; returns id */
#define MIME_GFXSHARE_OPEN_NAME 3  /* a handle to the object of a name */
#define MIME_GFXSHARE_OPEN_LEGACY 4 /* a handle to the object of a legacy shared handle */
#define MIME_GFXSHARE_ACQUIRE 5    /* takes a keyed mutex with a key, waiting timeout milliseconds */
#define MIME_GFXSHARE_RELEASE 6    /* releases it, leaving the key */
#define MIME_GFXSHARE_RETIRE 7     /* the creator is gone: its legacy shared handle stops opening */
#define MIME_GFXSHARE_ABANDON 8    /* the device that holds a keyed mutex is gone: the next acquire is told so */

/* flags of an object. */
#define MIME_GFXSHARE_INHERIT 0x1       /* create: the handle is inherited */
#define MIME_GFXSHARE_KEYED_MUTEX 0x2   /* create, and what open says: the resource is a keyed mutex too */
#define MIME_GFXSHARE_LEGACY 0x4        /* create: also reachable through a legacy shared handle, returned in legacy */

#define MIME_GFXSHARE_VALIDATE_EVENT 9 /* require a user event with modify-state access */

typedef struct MimeGfxShare {
    ULONG64 Handle;  /* in for open, acquire and release; out for create and open_name */
    ULONG64 Id;      /* out: the id the host knows the object by */
    ULONG64 Name;    /* in: a pointer to a wide string or 0 */
    ULONG64 Data;    /* in for create, out for open: a pointer to the description */
    ULONG64 Key;     /* the keyed mutex's key */
    ULONG Kind;
    ULONG Size;      /* the bytes of data; capacity in, bytes out when opening */
    ULONG Flags;
    ULONG Legacy;    /* the legacy shared handle: out for create, in for open_legacy and retire */
    ULONG Timeout;   /* milliseconds, 0xFFFFFFFF forever */
    ULONG Reserved;
} MimeGfxShare;

/* shared resource description: fixed width fields, so 32-bit, 64-bit, direct3d 11 and 12 all read it the same. */
#define MIME_SHARE_MAGIC 0x52485347u /* GSHR */

enum {
    MIME_SHARE_TEXTURE = 1,
    MIME_SHARE_BUFFER = 2,
    MIME_SHARE_FENCE = 3,
};

/* bind capabilities, mapped to both direct3d 12 resource flags and direct3d 11 bind flags. */
enum {
    MIME_SHARE_CAN_RENDER = 0x1,
    MIME_SHARE_CAN_DEPTH = 0x2,
    MIME_SHARE_CAN_WRITE = 0x4,    /* unordered access. */
    MIME_SHARE_CAN_READ = 0x8,     /* shader resource, absent when denied. */
    MIME_SHARE_CUBE = 0x10,
    MIME_SHARE_ORIGIN_D3D12 = 0x20,
    MIME_SHARE_NT_HANDLE = 0x40,
};

typedef struct MimeShareBlob {
    UINT32 magic;
    UINT32 kind;
    UINT32 caps;          /* MIME_SHARE_* above. */
    UINT32 dimension;     /* 1, 2 or 3. */
    UINT32 format;        /* DXGI_FORMAT. */
    UINT32 width;
    UINT32 height;
    UINT32 depth;         /* array size for 1d and 2d. */
    UINT32 mips;
    UINT32 samples;
    UINT32 quality;
    UINT32 d3d11_bind;    /* reported back by a direct3d 11 opener. */
    UINT32 d3d11_misc;
    UINT32 d3d12_flags;
    UINT32 d3d12_heap_flags;
    UINT32 vk_format;     /* the VkImageCreateInfo the exporter used. */
    UINT32 vk_usage;
    UINT32 vk_flags;
    UINT32 vk_layers;
    UINT32 type_index;    /* the importer allocates with the exporter's memory type and size. */
    UINT64 memory_size;
    UINT64 size;          /* buffers only. */
    LUID adapter;
    UINT32 fence_flags;   /* D3D12_FENCE_FLAGS. */
    UINT32 reserved[3];
} MimeShareBlob;

_Static_assert(sizeof(MimeShareBlob) <= MIME_GFXSHARE_MAX_DATA, "the description fits the kernel object");

#endif
