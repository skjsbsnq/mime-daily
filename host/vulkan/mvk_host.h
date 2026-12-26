/* host Vulkan wire context: per-process connections, handle tables and call dispatch. */
#ifndef MIME_MVK_HOST_H
#define MIME_MVK_HOST_H

#include "../vmm/vmm.h"

#include <pthread.h>

#include <mime/mvk_wire.h>

#include "mvk_protocol.h"
#include "mvk_dispatch.h"

#define ARENA_SIZE (64u << 20)

typedef struct MvkConnection MvkConnection;

struct MvkConnection {
    MimeVm *vm;
    uint32_t index;
    /* Opt-in diagnostics, owned for the complete connection lifetime. */
    struct MimeHostProfile *profile;
    struct MvkMirrorProfile *mirror_profile;
    MvkHeader *header;
    uint8_t *ring;
    uint8_t *reply;
    pthread_t thread;
    MimeWake *kick; /* what the thread sleeps on with no call to run. */
    bool closing; /* accessed atomically by the connection and close threads. */
    volatile uint32_t syncing; /* reads of the screen waiting for what the guest posted, see mime_vk_sync. */

    /* handle-table chunks never move, allowing recording threads to read while new handles are bound. */
    uint64_t **handle_chunks;
    uint64_t *handle_chunk0;
    struct {
        uint64_t handle, id;
    } *reverse;        /* host handle to guest id, open addressing. */
    size_t reverse_size, reverse_used;

    void *library;
    PFN_vkGetInstanceProcAddr gipa;
    VkInstance instance;
    struct HostInstance *host_instance; /* the instance above when the guest's request for it is shared, see vulkan.c. */
    VkDevice device;
    VkPhysicalDevice physical_device;
    MvkDispatch fn;
    bool host_import; /* the device imports guest memory. */
#ifdef __linux__
    struct {
        VkPhysicalDevice physical;
        uint32_t types;
    } vram_caps[16];
    uint32_t vram_types; /* probed types enabled on the actual device */
    bool vram_failed;    /* stop reserving after a driver placement failure */
    MvkConnection *vram_next; /* this VM's enabled connections, under window_lock */
#endif
    bool pageable;    /* the device enabled pageable device-local memory. */
    bool timelines;   /* the device has timeline semaphores, whether the guest asked for them or not. */
    bool hdr_metadata; /* and VK_EXT_hdr_metadata. */
    bool dmabuf;       /* linux-dmabuf images can be presented directly. */
    bool gpl;          /* VK_EXT_graphics_pipeline_library with fast linking. */
    struct MvkD12PipeCache *d12pipe; /* host-side DXIL stage cache and GPL library cache; see d12pipe.c. */
    pthread_mutex_t queue_lock; /* compatibility fallback when per-queue synchronization is disabled. */
    struct MvkQueueSync *queue_sync;
    bool queue_sync_initialized;
    uint32_t queue_count;
    struct {
        VkQueue queue;
        uint32_t family;
    } queues[64];
    struct MvkWsi *wsi; /* vkwsi.c. */
    struct MvkVideo *video; /* video.c. */
    VkDeviceSize import_alignment;

    /* pipelines created asynchronously, ordered by their calls; see vulkan.c. */
    struct MvkJob *jobs, *last_job;
    pthread_mutex_t job_lock;
    pthread_cond_t job_done;
    volatile uint32_t jobs_finished;
    uint32_t jobs_seen;
    struct MvkShaderCache *shader_cache;

    /* command buffers recorded asynchronously since the last submission, newest first; see vulkan.c. */
    struct MvkRecord *records;
    struct MvkRecord *record_free;
    uint32_t record_free_count;
    uint32_t records_pending;
    uint32_t record_waiters;
    bool has_secondary;
    pthread_mutex_t record_lock;
    pthread_cond_t record_done;
    /* the command pool of each command buffer, open addressing. */
    struct {
        VkCommandBuffer buffer;
        VkCommandPool pool;
    } *buffer_pools;
    size_t buffer_pool_size, buffer_pool_used;

    /* timeline values the guest waits for, see vulkan.c. */
    struct {
        VkSemaphore semaphore;
        uint64_t target;
        bool lazy;
    } mirrors[MVK_MIRRORS];
    uint32_t mirror_count, mirror_hi;
    bool mirrors_pending;
    pthread_t watcher;
    bool watching;
    bool watch_waiting; /* a Vulkan wait snapshot is in use, protected by watch_lock. */
    volatile bool watch_stop;
    bool watch_in_vk;
    bool wake_pending;
    pthread_mutex_t watch_lock;
    pthread_cond_t watch_cond;
    pthread_cond_t watch_round;
    struct MvkWatch *watches;
    uint32_t watch_count, watch_capacity;
    VkSemaphore wake;
    uint64_t wake_value;
    uint64_t rounds;

    uint8_t *call;   /* a private copy of the call being run. */
    uint8_t *arena;
    uint8_t *record_scratch;
    size_t record_scratch_cap;

    /* live device objects indexed by handle using open addressing. */
    pthread_mutex_t live_lock;
    struct {
        uint64_t handle;
        uint32_t kind;
    } *live;
    size_t live_size, live_used;
};

uint64_t mvk_lookup(MvkConnection *c, uint64_t id);
void mvk_bind(MvkConnection *c, uint64_t id, uint64_t handle);
bool mvk_cas_handle(MvkConnection *c, uint64_t id, uint64_t expected, uint64_t replacement);
/* tracks guest objects and destroys any remaining ones with the device. */
void mvk_track(MvkConnection *c, uint64_t handle, int kind);
void mvk_forget(MvkConnection *c, uint64_t handle);

typedef struct MvkCall {
    MvkDecoder in;
    MvkConnection *conn;
    const MvkDispatch *fn;
    VkCommandBuffer command_buffer; /* while a recorded stream is replayed. */
    MvkCallHeader header;
    MvkEncoder out;
    int replying;
    bool submit_follows;
    bool record_follows;
} MvkCall;

typedef void (*MvkRun)(MvkCall *c);

extern const MvkRun mvk_generated_commands[MVK_OP_GENERATED_COUNT];
extern const char *const mvk_generated_names[MVK_OP_GENERATED_COUNT];

uint64_t mvk_get_handle(MvkDecoder *d, int dispatchable);
void mvk_bind_id(MvkCall *c, uint64_t id, uint64_t handle);
uint64_t mvk_host_id(MvkEncoder *e, uint64_t handle);
void mvk_check(MvkCall *c, VkResult result, const char *what);
void mvk_unsupported(MvkCall *c, const char *what);
/* a call whose arguments did not decode: not run, an error for the guest. */
void mvk_malformed(MvkCall *c, const char *what);
MvkEncoder *mvk_reply_begin(MvkCall *c);
void mvk_reply_end(MvkCall *c);

void *mvk_get_chain(MvkDecoder *d);
void *mvk_get_out_shape(MvkDecoder *d, size_t size);
void mvk_get_out_shape_into(MvkDecoder *d, void *dst, size_t size);
void mvk_reply_chain(MvkEncoder *e, const void *next);
void mvk_reply_chain_struct(MvkEncoder *e, const VkBaseOutStructure *s);

/* the guest side encoders also build on the host; these never run there. */
void mvk_put_chain(MvkEncoder *e, const void *next);
uint64_t mvk_dispatch_id(const void *object);

/* host-owned OpenGL connection: its instance followed by a caller-created device. */
void mvk_prefault(void *host, uint64_t span);
bool mvk_internal_instance(MvkConnection *c, uint32_t api);
VkPhysicalDevice mvk_boot_physical(MvkConnection *c, uint32_t index);
void mvk_internal_device(MvkConnection *c, VkPhysicalDevice physical, VkDevice device, uint32_t family);

#ifdef __linux__
/* linux/vram.c: the kernel reserves a range before the driver maps it. */
/* Hold window_lock on first use. The limit is immutable for the life of the window. */
uint64_t mime_window_file_size(MimeVm *vm);
bool mvk_vram_probe(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, uint32_t type);
void mvk_vram_enable(MvkConnection *c, uint32_t types);
bool mvk_vram_disable(MvkConnection *c);
void mvk_vram_close(MvkConnection *c);
bool mvk_vram_place(MvkConnection *c, uint64_t pa, uint64_t size, VkDeviceMemory memory);
bool mvk_vram_unplace(MvkConnection *c, VkDeviceMemory memory);
bool mvk_vram_write(MvkConnection *c, uint64_t pa, const void *data, size_t size);
#endif

/* budget.c: device local memory is refused once it would leave the desktop less than its margin. */
/* after the dispatch table is loaded: allocations of the device go through the budget, and the guest sees it. */
void mvk_budget_hook(MvkConnection *c, const VkDeviceCreateInfo *info);
void mvk_budget_forget(VkDevice device);
/* whether size bytes of device local memory fit now, for what the driver allocates itself. */
bool mvk_budget_fits(MvkConnection *c, VkDeviceSize size);
VkResult mvk_budget_allocate(MvkConnection *c, const VkMemoryAllocateInfo *info, uint32_t bits, VkDeviceMemory *memory);

/* host-side DXIL compilation and graphics pipeline library fast linking; see d12pipe.c. */
typedef struct MvkD12HostStage {
    uint64_t h0;
    uint64_t h1;
    uint32_t stage;
    uint32_t vk_stage;
    uint32_t sample_count;
    uint32_t flags;
    uint32_t inf_nan_widths;
    uint32_t wave_size;
    uint32_t wave_min;
    uint32_t wave_max;
    uint32_t wave_stages;
    uint32_t binding_count;
    uint32_t binding_stride;
    uint32_t dxil_size;
    const void *bindings;
    const void *dxil;
} MvkD12HostStage;

void mvk_d12pipe_preregister(MvkConnection *c, uint32_t stage_count, const MvkD12HostStage *stages);
VkResult mvk_d12pipe_graphics(MvkConnection *c, VkDevice device, VkPipelineCache cache,
                              const VkGraphicsPipelineCreateInfo *info, uint32_t stage_count,
                              const MvkD12HostStage *stages, uint64_t pipeline_id, VkPipeline *out);
VkResult mvk_d12pipe_compute(MvkConnection *c, VkDevice device, VkPipelineCache cache,
                             const VkComputePipelineCreateInfo *info, const MvkD12HostStage *stage, VkPipeline *out);
void mvk_d12pipe_touch(MvkConnection *c, uint64_t pipeline_id);
void mvk_d12pipe_forget_pipeline(MvkConnection *c, uint64_t pipeline_id);
void mvk_d12pipe_forget_layout(MvkConnection *c, VkPipelineLayout layout);
void mvk_d12pipe_forget_cache(MvkConnection *c, VkPipelineCache cache);
void mvk_d12pipe_close(MvkConnection *c);

/* vkwsi.c: surfaces and swapchains. */
extern const char *const mvk_wsi_instance_extensions[];
bool mvk_wsi_device_extension(const char *name);
void mvk_wsi_create_swapchain(MvkCall *call);
void mvk_wsi_destroy_swapchain(MvkCall *call);
void mvk_wsi_acquire(MvkCall *call);
void mvk_wsi_present(MvkCall *call, uint32_t d12_slot);
void mvk_d12_submit_failed(MvkConnection *c, uint32_t slot, VkResult result);
void mvk_wsi_hdr_metadata(MvkCall *call);
/* where a present shows: the guest window it was made for, in the host window of its top level window. */
typedef struct MvkTarget {
    uint32_t window;  /* the host window. */
    uint32_t source;  /* the window the image was made for. */
    uint32_t order;   /* its place in the paint order of the tree, the front ones last. */
    MimeRect client;  /* its client area in the host window. */
    MimeRect visible; /* and the part of it that shows. */
    uint32_t stamp;   /* the guest's count of what it told, see MimeGpuSurfaceConfig. 0 without one. */
} MvkTarget;
/* source 0 is the one presenter of a window that shows one image. */
bool mvk_wsi_readback(uint32_t window, uint32_t source, void *pixels, uint32_t capacity_width, uint32_t capacity_height,
                      uint32_t stride, uint32_t *width, uint32_t *height, MimeRect *client, uint64_t *serial);
void mvk_wsi_close(MvkConnection *c);
/* the connection's instance made a surface of a host window. */
void mvk_instance_presented(MvkConnection *c);
/* every present sent so far submitted. */
void mvk_wsi_drain(MvkConnection *c);
/* every guest process's calls posted so far run and their presents shown or kept, for a read of what a window presented. */
void mime_vk_sync(void);
void mvk_wsi_drain_until(MvkConnection *c, uint64_t deadline);

/*
 * presents a bottom-first host-rendered image on a guest window, like a single-image swapchain. presentation
 * requires VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; rendering resumes after waiting on the semaphore returned by acquire.
 */
typedef struct Swapchain MvkImageChain;
MvkImageChain *mvk_wsi_chain_create(MvkConnection *c, VkImage image, VkFormat format, VkExtent2D extent);
void mvk_wsi_chain_present(MvkConnection *c, MvkImageChain *s, VkQueue queue, uint32_t family, VkSemaphore rendered,
                           const MvkTarget *target, bool sync);
VkSemaphore mvk_wsi_chain_acquire(MvkConnection *c, MvkImageChain *s);
void mvk_wsi_chain_destroy(MvkConnection *c, MvkImageChain *s);


/* vkshare.c: memory and semaphores shared across process devices. */
/* after the device is made: the driver calls the guest's sharing requests go through. */
void mvk_share_device_created(MvkConnection *c);
void mvk_share_export_memory(MvkCall *call);
void mvk_share_import_memory(MvkCall *call);
void mvk_share_export_semaphore(MvkCall *call);
void mvk_share_import_semaphore(MvkCall *call);
void mvk_mirror_refresh(MvkConnection *c, VkSemaphore semaphore);
void mvk_mirror_arm(MvkConnection *c, VkSemaphore semaphore, uint64_t value);
/* stops watching a semaphore before it is destroyed, waiting out a watcher that may still read it. */
void mvk_unwatch(MvkConnection *c, VkSemaphore semaphore);

#endif
