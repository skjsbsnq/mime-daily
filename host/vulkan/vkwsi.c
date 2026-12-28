/*
 * guest swapchains render into host images. a present blits one into a host window swapchain and draws the
 * guest frame around it, or on Wayland and macOS into a surface over the client area alone, a Metal layer on
 * macOS. a presenter owns the window surface until its last swapchain is destroyed, then returns it to the
 * window system.
 *
 * acquire and present have no replies. each image has a binary semaphore signaled by its present blit; the
 * next acquire waits for it before signaling the guest.
 *
 * a presenter thread per connection handles host acquire, blit and present, so display waits do not block
 * later guest calls. the connection thread consumes guest semaphores and signals a timeline value for the
 * blit, then queues the present. acquiring an image waits for its pending present to be submitted.
 */
#include "mvk_host.h"
#include "queue_sync.h"
#include "display.h"
#include "gamma.h"
#include "host_profile.h"
#include "wsi_release.h"
#include <mime/mvk_wsi_fifo.h>
#include <mime/mvk_wsi_trace.h>
#include <mime/vk_gpu_clock.h>

struct wl_display;
struct wl_surface;
typedef struct _XDisplay Display;
typedef unsigned long Window;
typedef unsigned long VisualID;
#include <vulkan/vulkan_wayland.h>
#include <vulkan/vulkan_xlib.h>
#ifdef __APPLE__
#include <vulkan/vulkan_metal.h>
#endif

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_IMAGES 8
#define MAX_HOST_IMAGES 16
#define FRAMES 3
#define EXPERIMENT_FRAMES 5
#define GPU_PROFILE_PERIOD 61
#define GPU_PROFILE_QUERIES 4
#define MAX_PRESENTERS 128
#define ACQUIRE_TIMEOUT_NS 100000000ull
/* a swapchain that stopped presenting this long gives the host swapchain's settings to another one. */
#define OWNER_IDLE_NS 500000000ull
/* how long a presenter outlives its last swapchain, for the one a resize makes next. */
#define PARK_NS 500000000ull
#define HIDE_NS 1000000000ull
#define MAX_PARKED 16
/* a capture keeps a copy of each frame this long, for the captures that follow it. */
#define LAST_KEEP_NS 5000000000ull
#define READBACK_TIMEOUT_NS 2000000000ull

const char *const mvk_wsi_instance_extensions[] = {
    VK_KHR_SURFACE_EXTENSION_NAME,
    VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME,
#ifdef __APPLE__
    VK_EXT_METAL_SURFACE_EXTENSION_NAME,
#else
    VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME,
    VK_KHR_XLIB_SURFACE_EXTENSION_NAME,
#endif
    nullptr,
};

bool mvk_wsi_device_extension(const char *name)
{
    return !strcmp(name, VK_KHR_SWAPCHAIN_EXTENSION_NAME) || !strcmp(name, VK_EXT_HDR_METADATA_EXTENSION_NAME);
}

/* what the values of an image mean: sRGB, scRGB where 1 is 80 nits, or BT.2020 through the curve of ST 2084. */
enum { SPACE_SDR, SPACE_SCRGB, SPACE_PQ };

typedef struct Presenter Presenter;

typedef struct Swapchain {
    struct Swapchain *next;
    uint64_t id;
    uint64_t serial; /* unique for the life of the process, unlike the address. */
    Presenter *presenter;
    VkFormat format;
    VkExtent2D extent;
    VkPresentModeKHR mode;
    uint32_t count;
    VkImage images[MAX_IMAGES];
    uint64_t image_ids[MAX_IMAGES];
    VkDeviceMemory memory[MAX_IMAGES];
    VkSemaphore released[MAX_IMAGES]; /* signaled by the last present of the image. */
    bool pending[MAX_IMAGES];
    uint32_t queued[MAX_IMAGES]; /* live jobs, through the return from native Present */
    MvkReleaseSlot release[MAX_IMAGES];
    uint64_t profile_job_id[MAX_IMAGES]; /* diagnostic correlation, under the WSI queue lock. */
    bool flip; /* bottom-first rows, as OpenGL stores them. */
    bool premultiplied; /* the alpha of the images shows what is behind the window. */
    bool compositor; /* The native presentation must preserve per-pixel alpha. */
    bool d3d11_fifo; /* marked by the windowed DX11 swapchain path, not inferred from FIFO alone. */
    bool image_semaphore; /* DX11 owns its wait semaphore per virtual image */
    uint32_t shown_refs[MAX_IMAGES]; /* pending capture/reshow reads of direct images */
    bool reshow_closed; /* destroy has closed admission of new reshow jobs */
    bool guest_rendered; /* D3D renders into these images, which stay in GENERAL for read-only presentation. */
    bool d3d12;
    uint32_t space;
    /* what draws the images of one of high dynamic range as another space. */
    VkImageView views[MAX_IMAGES];
    VkDescriptorPool pool;
    VkDescriptorSet sets[MAX_IMAGES];
    /* the mastering display the program described, under the convert lock. */
    bool has_metadata;
    VkHdrMetadataEXT metadata;
} Swapchain;

typedef struct Frame {
    VkCommandBuffer cmd;
    VkFence fence;
    VkSemaphore acquired;
    bool abandoned_fence; /* reset but neither the copy nor repair submit was accepted */
    uint64_t gpu_submit_ns;
    uint32_t gpu_queries;
} Frame;

/* display gamma: compose the frame into an image, then draw it through the ramp. */
typedef struct GammaPass {
    bool broken; /* could not be made: frames show without the ramp. */
    VkFormat format; /* of the render pass and pipeline. */
    VkRenderPass pass;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkSampler sampler;
    VkImage compose;
    VkDeviceMemory compose_memory;
    VkImageView compose_view;
    VkExtent2D compose_extent;
    VkFormat compose_format;
    VkImage ramp;
    VkDeviceMemory ramp_memory;
    VkImageView ramp_view;
    VkBuffer staging;
    VkDeviceMemory staging_memory;
    uint16_t *staging_map;
    uint32_t generation;
    bool ramp_stale; /* the staging buffer has a ramp update not yet uploaded. */
    bool ramp_valid;
    VkSwapchainKHR views_of;
    VkImageView views[MAX_HOST_IMAGES];
    VkFramebuffer framebuffers[MAX_HOST_IMAGES];
} GammaPass;

/* what makes the part of a layer its window shows opaque, whatever alpha the guest left in its image. */
typedef struct MaskPass {
    bool broken;
    VkFormat format;
    VkRenderPass pass;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkSwapchainKHR views_of;
    VkImageView views[MAX_HOST_IMAGES];
    VkFramebuffer framebuffers[MAX_HOST_IMAGES];
} MaskPass;

/* a guest image of high dynamic range drawn as another space, the size of the image. */
typedef struct ConvertTarget {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkFramebuffer framebuffer;
    VkExtent2D extent;
    uint32_t space;
} ConvertTarget;

/* how a frame of high dynamic range shows in standard range: the nits of its white, cut or rolled off above. */
typedef struct Tone {
    bool on;
    float white;
    bool roll;
} Tone;

typedef struct FifoPresent {
    MvkConnection *conn;
    VkQueue queue;
    VkSwapchainKHR chain;
    VkSemaphore done;
    uint32_t target, window, source, serial;
    VkResult result;
    uint64_t key;
    bool opaque;
} FifoPresent;

struct Presenter {
    pthread_t worker;
    pthread_mutex_t worker_lock;
    pthread_cond_t worker_cond;
    bool worker_started, worker_stop;
    FifoPresent *worker_task;
    FifoPresent *active_present; /* joined under lock, never takes a UI or presenter lock */
    VkQueue retirement_present_queue;
    uint32_t min_images, prefetched_target;
    VkSemaphore prefetched;
    VkFence prefetch_fence;
    uint32_t window;
    uint32_t source; /* the window of the guest it presents for, 0 when a window has one presenter. */
    uint32_t last_source; /* the window the last image was made for. */
    MvkTarget last_target;
    MvkTarget placed; /* the last the guest told of its layer, under g_presenters_lock. */
    MvkConnection *conn;
    int refs;
    unsigned captures;
    pthread_mutex_t lock;
    uint32_t generation;
    bool attached;
    bool hidden;
    bool keep_images; /* minimized while still mapped: keep swapchain buffer attached for restore animations. */
    bool needs_reshow;
    bool reshow_queued;
    bool hide_scheduled;
    uint64_t hide_until;

    VkSurfaceKHR surface;
    bool wayland_surface;
    bool surface_lost;
    uint32_t checked_family;
    bool supported;
    VkSwapchainKHR swapchain;
    VkFormat format;
    bool srgb;
    bool premultiplied; /* the swapchain composes with alpha. */
    /* it composes with alpha for a layer whose guest does not: clear past what its window shows of it, opaque there. */
    bool masked;
    bool opaque_wanted, opaque_fast, opaque_shared;
    bool premultiplied_wanted; /* what the last swapchain asked for, which the surface may not offer. */
    uint32_t space; /* of the swapchain. */
    bool deep_wanted; /* high dynamic range was asked for, which the surface may not offer. */
    bool metadata_set;
    VkHdrMetadataEXT metadata;
    /* the guest image as the swapchain's space, and as standard range for the copy when that is another. */
    ConvertTarget convert, standard;
    Tone tone;
    VkExtent2D extent;
    VkPresentModeKHR wanted_mode;
    VkPresentModeKHR actual_mode; /* diagnostic: the mode selected after fallback. */
    uint64_t mailbox_ready_floor; /* jobs preceding this native generation cannot be coalesced. */
    bool stale;
    /* the swapchain whose settings the host swapchain follows, and when it last presented. */
    uint64_t owner;
    uint64_t owner_seen;
    uint32_t count;
    VkImage images[MAX_HOST_IMAGES];
    VkSemaphore done[MAX_HOST_IMAGES];

    VkCommandPool pool;
    uint32_t pool_family;
    Frame frames[EXPERIMENT_FRAMES];
    uint32_t frame;
    uint32_t frame_capacity;
    bool extra_frames_failed;
    VkQueryPool gpu_pool;
    uint32_t gpu_bits, gpu_frames;
    double gpu_period;

    /* the guest surface: a copy the presenting thread keeps, and its image. */
    uint8_t *shadow;
    uint32_t shadow_width, shadow_height;
    MimeRect shadow_dirty;
    bool shadow_has_dirty;
    VkImage gdi;
    VkDeviceMemory gdi_memory;
    VkFormat gdi_format;
    uint32_t gdi_width, gdi_height;
    bool gdi_valid;
    VkBuffer staging;
    VkDeviceMemory staging_memory;
    uint8_t *staging_map;

    /* the guest image last presented, which stays as it is until the guest draws into it again. */
    Swapchain *shown_from;
    bool shown_snapshot; /* last contains the frame after the source was reacquired */
    uint32_t shown_index;
    VkExtent2D shown_extent;
    /* the last image the guest presented, kept for captures of the screen until want_last_until, and where it shows. */
    uint64_t want_last_until;
    VkImage last;
    VkDeviceMemory last_memory;
    VkExtent2D last_extent;
    VkFormat last_format;
    bool last_valid;
    MimeRect last_client;
    /* image serial and serial cached in the readback buffer. */
    uint64_t last_serial;
    uint64_t readback_serial;
    /* capture metadata has a separate lock because presentation holds the window lock for a frame. */
    pthread_mutex_t info_lock;
    bool info_valid;
    uint32_t info_width, info_height;
    MimeRect info_client;
    uint64_t info_serial;
    VkQueue last_queue; /* actual native queue, including for swapchain retirement */
    VkQueue last_copy_queue; /* the queue that wrote the presenter-owned snapshot */
    uint32_t last_family;
    VkBuffer readback;
    VkDeviceMemory readback_memory;
    uint8_t *readback_map;
    VkDeviceSize readback_size;
    bool readback_coherent;
    VkCommandBuffer pending_copy;
    VkFence pending_copy_fence;

    GammaPass gamma;
    MaskPass mask;
};

typedef struct PresentJob {
    struct PresentJob *next;
    Swapchain *s;
    uint32_t index;
    MvkTarget target;
    VkQueue queue;
    uint32_t family;
    uint64_t ready; /* the value of the ready timeline the guest's semaphores signal, 0 for none. */
    VkSemaphore direct_wait; /* owned by this swapchain image until it is acquired again */
    uint32_t d12_slot;
    bool fifo_handoff; /* single marked swapchain, ready signal successfully submitted on Q0 */
    uint64_t release_ticket; /* nonzero only for early Acquire; independent of queued[] lifetime */
    Presenter *reshow_presenter;
    uint64_t reshow_serial;
    uint64_t profile_id, enqueued_ns, profile_swapchain_serial, profile_extra;
    uint32_t profile_depth;
    uint64_t d11_key;
    bool display_failed; /* the copy released its source, but the display rejected it */
    FifoPresent native;
    Presenter *deferred;
} PresentJob;

typedef struct MvkWsi {
    bool capture_drain_closed;
    Swapchain *swapchains;
    /* the presenting thread and its presents, under lock. */
    pthread_t thread;
    bool running, busy, stop;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    PresentJob *first, *last;
    uint32_t profile_depth, profile_peak_depth;
    VkSemaphore ready;
    uint64_t ready_value;
    MvkReleaseSync *early_acquire;
    bool fifo_early_acquire;
    bool early_audited;
    bool mailbox_coalesce; /* experimental, default off; fixed for the connection. */
    bool mailbox_extra_images; /* independent Acquire experiment; never coalesces jobs. */
    bool mailbox_extra_frames; /* optional presenter resources for the extra images experiment. */
    bool opaque_fastpath; /* full opaque layers do not need an alpha-only draw. */
    bool opaque_hoi4;
    bool gpu_profile;
    bool mailbox_blocked; /* sticky after multiple swapchains/queues or a failed ready submission. */
    bool mailbox_created;
    VkQueue mailbox_queue; /* every signal of ready must have come from this actual queue. */
    /* presenters whose swapchain went, each with a reference until its time, and the thread that lets them go. */
    pthread_t park_thread;
    bool park_running, park_stop;
    pthread_mutex_t park_lock;
    pthread_cond_t park_cond;
    struct {
        Presenter *presenter;
        uint64_t until;
    } parked[MAX_PARKED];
    Presenter *hide_parked[MAX_PARKED];
    PFN_vkDestroySurfaceKHR DestroySurface;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR SurfaceSupport;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR SurfaceCapabilities;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR SurfaceFormats;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR SurfacePresentModes;
    PFN_vkCreateWaylandSurfaceKHR CreateWaylandSurface;
    PFN_vkCreateXlibSurfaceKHR CreateXlibSurface;
#ifdef __APPLE__
    PFN_vkCreateMetalSurfaceEXT CreateMetalSurface;
#endif
    PFN_vkCreateSwapchainKHR CreateSwapchain;
    PFN_vkDestroySwapchainKHR DestroySwapchain;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImages;
    PFN_vkAcquireNextImageKHR AcquireNextImage;
    PFN_vkQueuePresentKHR QueuePresent;
    PFN_vkSetHdrMetadataEXT SetHdrMetadata;
    /* what draws an image of high dynamic range as each space, made with the first swapchain of one. */
    pthread_mutex_t convert_lock;
    bool convert_tried, convert_ok;
    VkDescriptorSetLayout convert_set_layout;
    VkPipelineLayout convert_layout;
    VkSampler convert_sampler;
    struct {
        VkRenderPass pass;
        VkPipeline pipeline;
    } convert[3];
} MvkWsi;

static pthread_mutex_t g_presenters_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_capture_done = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_capture_drain_lock = PTHREAD_MUTEX_INITIALIZER;
/*
 * the NVIDIA driver frees a state of the whole GPU when a device gets its second swapchain, and a present of any device
 * that tested the state before the driver's lock reads it after, through null. presents hold this shared, a creation
 * holds it alone.
 */
#ifdef PTHREAD_RWLOCK_WRITER_NONRECURSIVE_INITIALIZER_NP
static pthread_rwlock_t g_swapchain_lock = PTHREAD_RWLOCK_WRITER_NONRECURSIVE_INITIALIZER_NP;
#else
static pthread_rwlock_t g_swapchain_lock = PTHREAD_RWLOCK_INITIALIZER;
#endif
static Presenter *g_presenters[MAX_PRESENTERS];
static uint64_t g_swapchain_serial;

static MvkWsi *wsi_of(MvkConnection *c)
{
    if (c->wsi)
        return c->wsi;
    MvkWsi *w = calloc(1, sizeof(*w));
    if (!w)
        return nullptr;
    pthread_mutex_init(&w->lock, nullptr);
    pthread_cond_init(&w->cond, nullptr);
    pthread_mutex_init(&w->convert_lock, nullptr);
    pthread_mutex_init(&w->park_lock, nullptr);
    pthread_cond_init(&w->park_cond, nullptr);
    const char *coalesce = getenv("MIME_VK_MAILBOX_COALESCE");
    w->mailbox_coalesce = coalesce && !strcmp(coalesce, "1");
    bool buffered = c->vm && c->vm->presenter_buffered;
    const char *extra_images = getenv("MIME_VK_MAILBOX_EXTRA_IMAGES");
    w->mailbox_extra_images = extra_images ? !strcmp(extra_images, "1") : buffered;
    const char *extra_frames = getenv("MIME_VK_MAILBOX_PRESENTER_SLOTS");
    w->mailbox_extra_frames = w->mailbox_extra_images && (extra_frames ? !strcmp(extra_frames, "1") : buffered);
    const char *opaque = getenv("MIME_VK_OPAQUE_FASTPATH");
    /* Throughput improves, but DX12 unlimited-frame P99 regressed in ABBA.
     * Keep this independent experiment off until that trade-off is resolved. */
    w->opaque_fastpath = opaque && !strcmp(opaque, "1");
    w->opaque_hoi4 = !opaque; /* an explicit 0 still opts out. */
    const char *gpu = getenv("MIME_VK_GPU_PROFILE");
    w->gpu_profile = c->profile && gpu && !strcmp(gpu, "1");
#ifdef __linux__
    const char *early = getenv("MIME_VK_D3D11_EARLY_ACQUIRE");
    w->fifo_early_acquire = !early || !strcmp(early, "1");
    if (c->header && c->timelines)
        w->early_acquire = MvkReleaseCreate();
#endif
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
#define INSTANCE(field, name) w->field = (typeof(w->field))c->gipa(c->instance, name)
#define DEVICE(field, name) w->field = (typeof(w->field))(c->device ? gdpa(c->device, name) : NULL)
    INSTANCE(DestroySurface, "vkDestroySurfaceKHR");
    INSTANCE(SurfaceSupport, "vkGetPhysicalDeviceSurfaceSupportKHR");
    INSTANCE(SurfaceCapabilities, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    INSTANCE(SurfaceFormats, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    INSTANCE(SurfacePresentModes, "vkGetPhysicalDeviceSurfacePresentModesKHR");
    INSTANCE(CreateWaylandSurface, "vkCreateWaylandSurfaceKHR");
    INSTANCE(CreateXlibSurface, "vkCreateXlibSurfaceKHR");
#ifdef __APPLE__
    INSTANCE(CreateMetalSurface, "vkCreateMetalSurfaceEXT");
#endif
    DEVICE(CreateSwapchain, "vkCreateSwapchainKHR");
    DEVICE(DestroySwapchain, "vkDestroySwapchainKHR");
    DEVICE(GetSwapchainImages, "vkGetSwapchainImagesKHR");
    DEVICE(AcquireNextImage, "vkAcquireNextImageKHR");
    DEVICE(QueuePresent, "vkQueuePresentKHR");
    if (c->hdr_metadata)
        DEVICE(SetHdrMetadata, "vkSetHdrMetadataEXT");
#undef INSTANCE
#undef DEVICE
    __atomic_store_n(&c->wsi, w, __ATOMIC_RELEASE);
    return w;
}

static bool can_present(const MvkWsi *w)
{
    return w && w->DestroySurface && w->SurfaceSupport && w->SurfaceCapabilities && w->SurfaceFormats &&
           w->SurfacePresentModes && w->CreateSwapchain && w->DestroySwapchain && w->GetSwapchainImages &&
           w->AcquireNextImage && w->QueuePresent;
}

static bool is_srgb(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
        return true;
    default:
        return false;
    }
}

static int32_t memory_type(MvkConnection *c, uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties props;
    c->fn.vkGetPhysicalDeviceMemoryProperties(c->physical_device, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
            return (int32_t)i;
    return -1;
}

/* a type of the bits in system memory, which the budget of video memory leaves alone. */
static int32_t system_memory_type(MvkConnection *c, uint32_t bits)
{
    VkPhysicalDeviceMemoryProperties props;
    c->fn.vkGetPhysicalDeviceMemoryProperties(c->physical_device, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((bits & (1u << i)) &&
            !(props.memoryHeaps[props.memoryTypes[i].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
            return (int32_t)i;
    return -1;
}

static VkQueue queue_family(MvkConnection *c, VkQueue queue, uint32_t *family)
{
    for (uint32_t i = 0; i < c->queue_count; i++) {
        if (c->queues[i].queue == queue) {
            *family = c->queues[i].family;
            return queue;
        }
    }
    return VK_NULL_HANDLE;
}

static bool family_graphics(MvkConnection *c, uint32_t family)
{
    uint32_t count = 0;
    c->fn.vkGetPhysicalDeviceQueueFamilyProperties(c->physical_device, &count, nullptr);
    VkQueueFamilyProperties props[32];
    count = count < 32 ? count : 32;
    c->fn.vkGetPhysicalDeviceQueueFamilyProperties(c->physical_device, &count, props);
    return family < count && (props[family].queueFlags & VK_QUEUE_GRAPHICS_BIT);
}

static VkSemaphore new_semaphore(MvkConnection *c)
{
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s = VK_NULL_HANDLE;
    c->fn.vkCreateSemaphore(c->device, &info, nullptr, &s);
    return s;
}

/* ------------------------------------------------------------------ swapchains. */

static void destroy_swapchain_images(MvkConnection *c, Swapchain *s)
{
    for (uint32_t i = 0; i < s->count; i++)
        if (s->views[i])
            c->fn.vkDestroyImageView(c->device, s->views[i], nullptr);
    if (s->pool)
        c->fn.vkDestroyDescriptorPool(c->device, s->pool, nullptr);
    for (uint32_t i = 0; i < s->count; i++) {
        if (s->images[i])
            c->fn.vkDestroyImage(c->device, s->images[i], nullptr);
        if (s->memory[i])
            c->fn.vkFreeMemory(c->device, s->memory[i], nullptr);
        if (s->released[i])
            c->fn.vkDestroySemaphore(c->device, s->released[i], nullptr);
    }
}

static bool convert_ready(MvkConnection *c, MvkWsi *w);
static bool convert_views(MvkConnection *c, MvkWsi *w, Swapchain *s);

static uint32_t space_of(VkFormat format, VkColorSpaceKHR space)
{
    if (space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && format == VK_FORMAT_R16G16B16A16_SFLOAT)
        return SPACE_SCRGB;
    if (space == VK_COLOR_SPACE_HDR10_ST2084_EXT &&
        (format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || format == VK_FORMAT_A2R10G10B10_UNORM_PACK32))
        return SPACE_PQ;
    return SPACE_SDR;
}

/*
 * (device id, swapchain id, flags, format, color space, width, height,
 * layers, usage, sharing, family count, families, present mode, view
 * format count, view formats, image count, image ids) -> result
 */
void mvk_wsi_create_swapchain(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    mvk_get_u64(d);
    uint64_t id = mvk_get_u64(d);
    uint32_t flags = mvk_get_u32(d);
    VkFormat format = (VkFormat)mvk_get_u32(d);
    uint32_t space = space_of(format, (VkColorSpaceKHR)mvk_get_u32(d));
    VkExtent2D extent = {mvk_get_u32(d), mvk_get_u32(d)};
    uint32_t layers = mvk_get_u32(d);
    VkImageUsageFlags usage = mvk_get_u32(d);
    VkSharingMode sharing = (VkSharingMode)mvk_get_u32(d);
    uint32_t family_count = mvk_get_u32(d);
    uint32_t families[16];
    for (uint32_t i = 0; i < family_count; i++) {
        uint32_t f = mvk_get_u32(d);
        if (i < 16)
            families[i] = f;
    }
    VkPresentModeKHR mode = (VkPresentModeKHR)mvk_get_u32(d);
    uint32_t view_count = mvk_get_u32(d);
    VkFormat views[16];
    for (uint32_t i = 0; i < view_count; i++) {
        VkFormat f = (VkFormat)mvk_get_u32(d);
        if (i < 16)
            views[i] = f;
    }
    uint32_t count = mvk_get_u32(d);
    uint64_t ids[MAX_IMAGES];
    for (uint32_t i = 0; i < count; i++) {
        uint64_t image = mvk_get_u64(d);
        if (i < MAX_IMAGES)
            ids[i] = image;
    }
    VkCompositeAlphaFlagBitsKHR composite = (VkCompositeAlphaFlagBitsKHR)mvk_get_u32(d);
    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    Swapchain *s = calloc(1, sizeof(*s));
    if (!d->error && c->device && s && count && count <= MAX_IMAGES && family_count <= 16 && view_count <= 16) {
        uint64_t hint = mvk_get_wsi_hint(d);
        bool direct = hint == MVK_D3D11_DIRECT_HINT;
        if (direct && (space || layers != 1 || sharing != VK_SHARING_MODE_EXCLUSIVE || !extent.width || !extent.height)) {
            free(s);
            mvk_put_u32(e, VK_ERROR_FORMAT_NOT_SUPPORTED);
            mvk_reply_end(call);
            return;
        }
        *s = (Swapchain){.id = id, .serial = __atomic_add_fetch(&g_swapchain_serial, 1, __ATOMIC_RELAXED),
                         .format = format, .extent = extent, .mode = mode, .count = count,
                         .d3d11_fifo = mode == VK_PRESENT_MODE_FIFO_KHR && layers == 1 &&
                                       sharing == VK_SHARING_MODE_EXCLUSIVE && !space &&
                                       (direct || (!flags && hint == MVK_D3D11_FIFO_HINT)),
                         .image_semaphore = mode != VK_PRESENT_MODE_FIFO_KHR && layers == 1 &&
                                            (direct || (!flags && hint == MVK_D3D11_IMAGE_HINT)),
                         .guest_rendered = direct,
                         .premultiplied = composite == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR};
        /* a mutable swapchain's views may differ in format; otherwise only usage the format allows. */
        bool mutable = (flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) != 0;
        /* one of high dynamic range is sampled by the pass that draws it as what the window shows. */
        if (space && !convert_ready(c, wsi_of(c)))
            space = SPACE_SDR;
        if (space)
            usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        VkFormatProperties fp;
        c->fn.vkGetPhysicalDeviceFormatProperties(c->physical_device, format, &fp);
        if (!mutable && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
            usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
        VkImageFormatListCreateInfo list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, view_count, views};
        VkImageCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = mutable && view_count ? &list : nullptr,
            .flags = mutable ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = format,
            .extent = {extent.width, extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = layers ? layers : 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = sharing,
            .queueFamilyIndexCount = sharing == VK_SHARING_MODE_CONCURRENT ? family_count : 0,
            .pQueueFamilyIndices = families,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        result = VK_SUCCESS;
        for (uint32_t i = 0; i < count && result == VK_SUCCESS; i++) {
            result = c->fn.vkCreateImage(c->device, &info, nullptr, &s->images[i]);
            if (result != VK_SUCCESS)
                break;
            VkMemoryRequirements req;
            c->fn.vkGetImageMemoryRequirements(c->device, s->images[i], &req);
            int32_t type = memory_type(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (type < 0)
                type = memory_type(c, req.memoryTypeBits, 0);
            VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
            result = type < 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                              : mvk_budget_allocate(c, &alloc, req.memoryTypeBits, &s->memory[i]);
            if (result == VK_SUCCESS)
                result = c->fn.vkBindImageMemory(c->device, s->images[i], s->memory[i], 0);
            s->released[i] = new_semaphore(c);
            if (!s->released[i] && result == VK_SUCCESS)
                result = VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        if (result == VK_SUCCESS && space && convert_views(c, c->wsi, s))
            s->space = space;
        if (result == VK_SUCCESS) {
            for (uint32_t i = 0; i < count; i++) {
                s->image_ids[i] = ids[i];
                mvk_bind(c, ids[i], (uint64_t)s->images[i]);
            }
            mvk_bind(c, id, (uint64_t)(uintptr_t)s);
            MvkWsi *w = wsi_of(c);
            if (direct) {
                const char *audit = getenv("MIME_VK_WSI_AUDIT");
                if (audit && !strcmp(audit, "1"))
                    mime_info("vulkan: d3d11 direct images conn=%u chain=%llu mode=%u extent=%ux%u count=%u",
                              c->index, (unsigned long long)s->serial, mode, extent.width, extent.height, count);
            }
            if (w) {
                pthread_mutex_lock(&w->lock);
                if (w->mailbox_created)
                    w->mailbox_blocked = true;
                w->mailbox_created = true;
                s->next = w->swapchains;
                w->swapchains = s;
                pthread_mutex_unlock(&w->lock);
            }
        } else {
            destroy_swapchain_images(c, s);
            mime_warn("vulkan: cannot make the images of a %ux%u swapchain (%d)", extent.width, extent.height,
                      (int)result);
        }
    }
    if (result != VK_SUCCESS)
        free(s);
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

/* ------------------------------------------------------------------ presenters. */

static uint64_t time_left(uint64_t deadline)
{
    uint64_t now = mime_now_ns();
    return deadline > now ? deadline - now : 0;
}

static bool lock_until(pthread_mutex_t *lock, uint64_t deadline)
{
    int status;
    while ((status = pthread_mutex_trylock(lock)) == EBUSY && time_left(deadline)) {
        const struct timespec pause = {0, 100000};
        nanosleep(&pause, nullptr);
    }
    return status == 0;
}

/* Keep a timed-out copy's resources alive until the GPU is done with them. */
static VkResult finish_copy(MvkConnection *c, Presenter *p, uint64_t timeout)
{
    if (!p->pending_copy_fence)
        return VK_SUCCESS;
    VkResult result = c->fn.vkWaitForFences(c->device, 1, &p->pending_copy_fence, VK_TRUE, timeout);
    if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
        return result;
    c->fn.vkDestroyFence(c->device, p->pending_copy_fence, nullptr);
    c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &p->pending_copy);
    p->pending_copy = VK_NULL_HANDLE;
    p->pending_copy_fence = VK_NULL_HANDLE;
    return result;
}

static void finish_frame_gpu(MvkConnection *c, Presenter *p, Frame *f, VkResult completed)
{
    uint32_t count = f->gpu_queries;
    if (!count)
        return;
    f->gpu_queries = 0;
    if (completed != VK_SUCCESS) {
        MhpCount(c->profile, "wsi_gpu_fence_error", 1);
        return;
    }
    double age = (double)(mime_now_ns() - f->gpu_submit_ns);
    uint32_t first = (uint32_t)(f - p->frames) * GPU_PROFILE_QUERIES;
    MimeVkTimestamp rows[GPU_PROFILE_QUERIES] = {};
    VkResult r = c->fn.vkGetQueryPoolResults(c->device, p->gpu_pool, first, count,
                    count * sizeof(rows[0]), rows, sizeof(rows[0]),
                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    if (r != VK_SUCCESS && r != VK_NOT_READY) {
        MhpCount(c->profile, "wsi_gpu_read_error", 1);
        return;
    }
    const char *names[] = {"wsi_gpu_client_blit", "wsi_gpu_alpha_mask"};
    for (uint32_t i = 0; i < count / 2; i++) {
        uint64_t ns;
        if (mime_vk_timestamp_delta(rows[2 * i], rows[2 * i + 1], p->gpu_bits, p->gpu_period, age, &ns))
            MhpAdd(c->profile, names[i], ns);
        else
            MhpCount(c->profile, "wsi_gpu_invalid_pair", 1);
    }
}

static void wait_frames(MvkConnection *c, Presenter *p)
{
    finish_copy(c, p, UINT64_MAX);
    for (uint32_t i = 0; i < EXPERIMENT_FRAMES; i++) {
        Frame *f = &p->frames[i];
        if (f->fence && !f->abandoned_fence) {
            VkResult r = c->fn.vkWaitForFences(c->device, 1, &f->fence, VK_TRUE, UINT64_MAX);
            if (f->gpu_queries)
                finish_frame_gpu(c, p, f, r);
        }
    }
}

static void mask_drop_views(MvkConnection *c, Presenter *p)
{
    MaskPass *m = &p->mask;
    for (uint32_t i = 0; i < MAX_HOST_IMAGES; i++) {
        if (m->framebuffers[i])
            c->fn.vkDestroyFramebuffer(c->device, m->framebuffers[i], nullptr);
        if (m->views[i])
            c->fn.vkDestroyImageView(c->device, m->views[i], nullptr);
        m->framebuffers[i] = VK_NULL_HANDLE;
        m->views[i] = VK_NULL_HANDLE;
    }
    m->views_of = VK_NULL_HANDLE;
}

static void mask_destroy(MvkConnection *c, Presenter *p)
{
    MaskPass *m = &p->mask;
    mask_drop_views(c, p);
    if (m->pipeline)
        c->fn.vkDestroyPipeline(c->device, m->pipeline, nullptr);
    if (m->pass)
        c->fn.vkDestroyRenderPass(c->device, m->pass, nullptr);
    if (m->layout)
        c->fn.vkDestroyPipelineLayout(c->device, m->layout, nullptr);
    *m = (MaskPass){};
}

static void gamma_drop_views(MvkConnection *c, Presenter *p)
{
    GammaPass *g = &p->gamma;
    for (uint32_t i = 0; i < MAX_HOST_IMAGES; i++) {
        if (g->framebuffers[i])
            c->fn.vkDestroyFramebuffer(c->device, g->framebuffers[i], nullptr);
        if (g->views[i])
            c->fn.vkDestroyImageView(c->device, g->views[i], nullptr);
        g->framebuffers[i] = VK_NULL_HANDLE;
        g->views[i] = VK_NULL_HANDLE;
    }
    g->views_of = VK_NULL_HANDLE;
}

static void early_acquire_failed(MvkConnection *, MvkReleaseSync *, VkResult, const char *);

static void *fifo_present_main(void *arg)
{
    FifoPresent *op = arg;
    MvkConnection *c = op->conn;
    VkPresentInfoKHR info = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &op->done, 1, &op->chain,
                             &op->target, nullptr};
    MvkQueueGuard guard = MvkQueueEnter(c, op->queue);
    pthread_rwlock_rdlock(&g_swapchain_lock);
    uint64_t begin = op->key ? mime_now_ns() : 0;
    op->result = c->wsi->QueuePresent(op->queue, &info);
    uint64_t end = op->key ? mime_now_ns() : 0;
    pthread_rwlock_unlock(&g_swapchain_lock);
    MvkQueueLeave(&guard);
    if (op->key)
        mime_info("vulkan: fifo-c-present conn=%u key=%016llx queue=%p mutex=%p begin=%llu end=%llu result=%d",
                  c->index, (unsigned long long)op->key, (void *)op->queue,
                  (void *)MvkQueueMutex(c, op->queue), (unsigned long long)begin, (unsigned long long)end, op->result);
    return nullptr;
}

/* One persistent worker per eligible presenter. It owns no UI or presenter
 * lock, so retirement can wait under the presenter lock. */
static void *fifo_worker(void *arg)
{
    Presenter *p = arg;
    pthread_mutex_lock(&p->worker_lock);
    for (;;) {
        while (!p->worker_task && !p->worker_stop)
            pthread_cond_wait(&p->worker_cond, &p->worker_lock);
        if (!p->worker_task)
            break;
        FifoPresent *task = p->worker_task;
        pthread_mutex_unlock(&p->worker_lock);
        fifo_present_main(task);
        pthread_mutex_lock(&p->worker_lock);
        p->worker_task = nullptr;
        pthread_cond_signal(&p->worker_cond);
    }
    pthread_mutex_unlock(&p->worker_lock);
    return nullptr;
}

static bool dispatch_fifo(Presenter *p, FifoPresent *op)
{
    if (!p->worker_started) {
        if (pthread_mutex_init(&p->worker_lock, nullptr))
            return false;
        if (pthread_cond_init(&p->worker_cond, nullptr)) {
            pthread_mutex_destroy(&p->worker_lock);
            return false;
        }
        if (pthread_create(&p->worker, nullptr, fifo_worker, p)) {
            pthread_cond_destroy(&p->worker_cond);
            pthread_mutex_destroy(&p->worker_lock);
            return false;
        }
        p->worker_started = true;
    }
    pthread_mutex_lock(&p->worker_lock);
    p->worker_task = op;
    pthread_cond_signal(&p->worker_cond);
    pthread_mutex_unlock(&p->worker_lock);
    return true;
}

static void finish_fifo_present(MvkConnection *c, Presenter *p)
{
    FifoPresent *op = p->active_present;
    if (!op)
        return;
    pthread_mutex_lock(&p->worker_lock);
    while (p->worker_task)
        pthread_cond_wait(&p->worker_cond, &p->worker_lock);
    pthread_mutex_unlock(&p->worker_lock);
    p->active_present = nullptr;
    if (op->result != VK_SUCCESS)
        p->stale = true;
    if (op->result != VK_SUCCESS && op->result != VK_SUBOPTIMAL_KHR && op->result != VK_ERROR_OUT_OF_DATE_KHR)
        early_acquire_failed(c, c->wsi->early_acquire, op->result, "FIFO present");
}

/* A successful acquire owns a target until presentation or generation teardown.
 * The separate WSI fence covers the signal operation even with no copy submit. */
static void discard_prefetch(MvkConnection *c, Presenter *p)
{
    if (!p->prefetched)
        return;
    VkResult r = c->fn.vkWaitForFences(c->device, 1, &p->prefetch_fence, VK_TRUE, UINT64_MAX);
    if (r != VK_SUCCESS)
        early_acquire_failed(c, c->wsi->early_acquire, r, "prefetch retirement");
    c->fn.vkDestroySemaphore(c->device, p->prefetched, nullptr);
    c->fn.vkDestroyFence(c->device, p->prefetch_fence, nullptr);
    p->prefetched = VK_NULL_HANDLE;
    p->prefetch_fence = VK_NULL_HANDLE;
}

/* the host swapchain goes once no present waits for its semaphores. */
static void drop_swapchain(MvkConnection *c, Presenter *p)
{
    MvkWsi *w = c->wsi;
    finish_fifo_present(c, p);
    if (p->retirement_present_queue) {
        MvkQueueGuard guard = MvkQueueEnter(c, p->retirement_present_queue);
        VkResult idle = c->fn.vkQueueWaitIdle(p->retirement_present_queue);
        MvkQueueLeave(&guard);
        if (idle != VK_SUCCESS && c->queue_sync && p->retirement_present_queue == c->queue_sync->present_queue)
            early_acquire_failed(c, w->early_acquire, idle, "presentation queue retirement");
        p->retirement_present_queue = VK_NULL_HANDLE;
    }
    discard_prefetch(c, p);
    gamma_drop_views(c, p);
    mask_drop_views(c, p);
    for (uint32_t i = 0; i < p->count; i++) {
        if (p->done[i])
            c->fn.vkDestroySemaphore(c->device, p->done[i], nullptr);
        p->done[i] = VK_NULL_HANDLE;
    }
    if (p->swapchain)
        w->DestroySwapchain(c->device, p->swapchain, nullptr);
    p->swapchain = VK_NULL_HANDLE;
    p->count = 0;
    p->metadata_set = false;
}

/* Called under the presenter lock before replacing or retiring a shown source. */
static void clear_shown(Presenter *p)
{
    Swapchain *s = p->shown_from;
    if (s && s->guest_rendered && !p->shown_snapshot)
        __atomic_sub_fetch(&s->shown_refs[p->shown_index], 1, __ATOMIC_RELEASE);
    p->shown_from = nullptr;
    p->shown_snapshot = false;
}

static void drop_last(MvkConnection *c, Presenter *p)
{
    if (p->last)
        c->fn.vkDestroyImage(c->device, p->last, nullptr);
    if (p->last_memory)
        c->fn.vkFreeMemory(c->device, p->last_memory, nullptr);
    if (p->readback)
        c->fn.vkDestroyBuffer(c->device, p->readback, nullptr);
    if (p->readback_memory)
        c->fn.vkFreeMemory(c->device, p->readback_memory, nullptr);
    p->last = VK_NULL_HANDLE;
    p->last_memory = VK_NULL_HANDLE;
    p->last_valid = false;
    p->last_copy_queue = VK_NULL_HANDLE;
    p->readback = VK_NULL_HANDLE;
    p->readback_memory = VK_NULL_HANDLE;
    p->readback_map = nullptr;
    p->readback_size = 0;
    p->readback_serial = 0;
}

static void drop_gdi(MvkConnection *c, Presenter *p)
{
    if (p->gdi)
        c->fn.vkDestroyImage(c->device, p->gdi, nullptr);
    if (p->gdi_memory)
        c->fn.vkFreeMemory(c->device, p->gdi_memory, nullptr);
    if (p->staging)
        c->fn.vkDestroyBuffer(c->device, p->staging, nullptr);
    if (p->staging_memory)
        c->fn.vkFreeMemory(c->device, p->staging_memory, nullptr);
    p->gdi = VK_NULL_HANDLE;
    p->gdi_memory = p->staging_memory = VK_NULL_HANDLE;
    p->staging = VK_NULL_HANDLE;
    p->staging_map = nullptr;
    p->gdi_valid = false;
}

static void gamma_drop_compose(MvkConnection *c, GammaPass *g);
static void convert_drop(MvkConnection *c, ConvertTarget *t);

/* the window shows nothing for now: what is the window's size goes, and comes back at the next present that shows. */
static void drop_window_images(MvkConnection *c, Presenter *p)
{
    wait_frames(c, p);
    drop_swapchain(c, p);
    if (!p->shown_snapshot)
        drop_last(c, p);
    drop_gdi(c, p);
    gamma_drop_compose(c, &p->gamma);
    convert_drop(c, &p->convert);
    convert_drop(c, &p->standard);
}

static bool has_window_images(const Presenter *p)
{
    return p->swapchain || (p->last && !p->shown_snapshot) || p->gdi || p->gamma.compose ||
           p->convert.image || p->standard.image;
}

static void drop_surface(MvkConnection *c, Presenter *p)
{
    drop_window_images(c, p);
    if (p->surface)
        c->wsi->DestroySurface(c->instance, p->surface, nullptr);
    p->surface = VK_NULL_HANDLE;
    p->wayland_surface = false;
    p->surface_lost = false;
    p->checked_family = UINT32_MAX;
}

static void gamma_destroy(MvkConnection *c, Presenter *p);

/* the device must be idle before destroying the presenter. */
static void destroy_presenter(MvkConnection *c, Presenter *p)
{
    pthread_mutex_lock(&p->lock);
    clear_shown(p);
    drop_surface(c, p);
    for (uint32_t i = 0; i < EXPERIMENT_FRAMES; i++) {
        if (p->frames[i].fence)
            c->fn.vkDestroyFence(c->device, p->frames[i].fence, nullptr);
        if (p->frames[i].acquired)
            c->fn.vkDestroySemaphore(c->device, p->frames[i].acquired, nullptr);
    }
    if (p->worker_started) {
        pthread_mutex_lock(&p->worker_lock);
        p->worker_stop = true;
        pthread_cond_signal(&p->worker_cond);
        pthread_mutex_unlock(&p->worker_lock);
        pthread_join(p->worker, nullptr);
        pthread_cond_destroy(&p->worker_cond);
        pthread_mutex_destroy(&p->worker_lock);
    }
    if (p->pool)
        c->fn.vkDestroyCommandPool(c->device, p->pool, nullptr);
    if (p->gpu_pool)
        c->fn.vkDestroyQueryPool(c->device, p->gpu_pool, nullptr);
    gamma_destroy(c, p);
    mask_destroy(c, p);
    bool attached = p->attached;
    pthread_mutex_unlock(&p->lock);
    pthread_mutex_destroy(&p->lock);
    pthread_mutex_destroy(&p->info_lock);
    if (attached)
        mime_ui_vk_detach(p->window, p->source);
    free(p->shadow);
    free(p);
}

/* creates a presenter unless another connection owns the window. */
static Presenter *presenter_get(MvkConnection *c, uint32_t window, uint32_t source)
{
    pthread_mutex_lock(&g_presenters_lock);
    Presenter *p = nullptr, **slot = nullptr;
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        if (g_presenters[i] && g_presenters[i]->window == window && g_presenters[i]->source == source)
            p = g_presenters[i];
        else if (!g_presenters[i] && !slot)
            slot = &g_presenters[i];
    }
    if (p && p->conn != c)
        p = nullptr;
    else if (!p && slot && (p = calloc(1, sizeof(*p)))) {
        p->window = window;
        p->source = source;
        p->conn = c;
        p->checked_family = UINT32_MAX;
        p->pool_family = UINT32_MAX;
        pthread_mutex_init(&p->lock, nullptr);
        pthread_mutex_init(&p->info_lock, nullptr);
        *slot = p;
    }
    if (p)
        p->refs++;
    pthread_mutex_unlock(&g_presenters_lock);
    return p;
}

static void presenter_put(MvkConnection *c, Presenter *p)
{
    if (!p)
        return;
    pthread_mutex_lock(&g_presenters_lock);
    bool last = --p->refs == 0;
    if (last) {
        pthread_mutex_lock(&p->lock);
        clear_shown(p);
        pthread_mutex_unlock(&p->lock);
        for (int i = 0; i < MAX_PRESENTERS; i++)
            if (g_presenters[i] == p)
                g_presenters[i] = nullptr;
        /* Let the owner release GPU resources after capture, never on the capture's caller. */
        while (p->captures)
            pthread_cond_wait(&g_capture_done, &g_presenters_lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    if (last) {
        MvkDeviceGuard guard = MvkDeviceEnter(c);
        c->fn.vkDeviceWaitIdle(c->device);
        MvkDeviceLeave(&guard);
        destroy_presenter(c, p);
    }
}

static void presenter_hide_park(MvkConnection *c, Presenter *p);

static void *parking_main(void *arg)
{
    MvkConnection *c = arg;
    MvkWsi *w = c->wsi;
    mime_set_thread_name("mime-vk-park");
    pthread_mutex_lock(&w->park_lock);
    while (!w->park_stop) {
        uint64_t now = mime_now_ns(), next = 0;
        Presenter *gone = nullptr, *hide_gone = nullptr;
        for (int i = 0; i < MAX_PARKED && !gone; i++) {
            if (!w->parked[i].presenter)
                continue;
            if (w->parked[i].until <= now) {
                gone = w->parked[i].presenter;
                w->parked[i].presenter = nullptr;
            } else if (!next || w->parked[i].until < next) {
                next = w->parked[i].until;
            }
        }
        for (int i = 0; i < MAX_PARKED && !gone && !hide_gone; i++) {
            Presenter *hp = w->hide_parked[i];
            if (!hp)
                continue;
            uint64_t due = __atomic_load_n(&hp->hide_until, __ATOMIC_ACQUIRE);
            if (due <= now) {
                hide_gone = hp;
                w->hide_parked[i] = nullptr;
            } else if (!next || due < next) {
                next = due;
            }
        }
        if (gone) {
            pthread_mutex_unlock(&w->park_lock);
            presenter_put(c, gone);
            pthread_mutex_lock(&w->park_lock);
        } else if (hide_gone) {
            pthread_mutex_unlock(&w->park_lock);
            bool re_park = false;
            pthread_mutex_lock(&hide_gone->lock);
            hide_gone->hide_scheduled = false;
            uint64_t cur = mime_now_ns();
            if (hide_gone->hidden && !hide_gone->keep_images && hide_gone->hide_until <= cur &&
                has_window_images(hide_gone)) {
                if (hide_gone->last_queue) {
                    MvkQueueGuard guard = MvkQueueEnter(c, hide_gone->last_queue);
                    c->fn.vkQueueWaitIdle(hide_gone->last_queue);
                    MvkQueueLeave(&guard);
                } else {
                    MvkDeviceGuard guard = MvkDeviceEnter(c);
                    c->fn.vkDeviceWaitIdle(c->device);
                    MvkDeviceLeave(&guard);
                }
                drop_window_images(c, hide_gone);
            } else if (hide_gone->hidden && !hide_gone->keep_images && hide_gone->hide_until > cur &&
                       has_window_images(hide_gone)) {
                hide_gone->hide_scheduled = true;
                hide_gone->refs++;
                re_park = true;
            }
            pthread_mutex_unlock(&hide_gone->lock);
            if (re_park)
                presenter_hide_park(c, hide_gone);
            presenter_put(c, hide_gone);
            pthread_mutex_lock(&w->park_lock);
        } else if (next) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            uint64_t at = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec + (next - now);
            ts = (struct timespec){(time_t)(at / 1000000000ull), (long)(at % 1000000000ull)};
            pthread_cond_timedwait(&w->park_cond, &w->park_lock, &ts);
        } else {
            pthread_cond_wait(&w->park_cond, &w->park_lock);
        }
    }
    pthread_mutex_unlock(&w->park_lock);
    return nullptr;
}

static void presenter_hide_park(MvkConnection *c, Presenter *p)
{
    MvkWsi *w = c->wsi;
    if (!w) {
        pthread_mutex_lock(&p->lock);
        p->hide_scheduled = false;
        pthread_mutex_unlock(&p->lock);
        presenter_put(c, p);
        return;
    }
    pthread_mutex_lock(&w->park_lock);
    if (!w->park_running && !w->park_stop)
        w->park_running = !pthread_create(&w->park_thread, nullptr, parking_main, c);
    int slot = -1;
    bool held = false;
    for (int i = 0; i < MAX_PARKED && w->park_running && !w->park_stop; i++) {
        if (w->hide_parked[i] == p) {
            slot = i;
            held = true;
            break;
        }
        if (!w->hide_parked[i] && slot < 0)
            slot = i;
    }
    if (slot >= 0 && !held) {
        w->hide_parked[slot] = p;
        pthread_cond_broadcast(&w->park_cond);
    } else if (held) {
        pthread_cond_broadcast(&w->park_cond);
    }
    pthread_mutex_unlock(&w->park_lock);
    if (slot < 0 || held) {
        if (slot < 0) {
            pthread_mutex_lock(&p->lock);
            p->hide_scheduled = false;
            pthread_mutex_unlock(&p->lock);
        }
        presenter_put(c, p);
    }
}

/*
 * takes the reference of a swapchain that goes. a program that resizes its window destroys its swapchain and makes
 * another, and the presenter the next one finds keeps the window's surface and what it shows in between.
 */
static void presenter_park(MvkConnection *c, Presenter *p)
{
    MvkWsi *w = c->wsi;
    pthread_mutex_lock(&w->park_lock);
    if (!w->park_running && !w->park_stop)
        w->park_running = !pthread_create(&w->park_thread, nullptr, parking_main, c);
    int slot = -1;
    bool held = false;
    for (int i = 0; i < MAX_PARKED && w->park_running; i++) {
        if (w->parked[i].presenter == p) {
            slot = i;
            held = true;
            break;
        }
        if (!w->parked[i].presenter && slot < 0)
            slot = i;
    }
    if (slot >= 0) {
        w->parked[slot].presenter = p;
        w->parked[slot].until = mime_now_ns() + PARK_NS;
        pthread_cond_broadcast(&w->park_cond);
    }
    pthread_mutex_unlock(&w->park_lock);
    if (slot < 0 || held)
        presenter_put(c, p);
}

static void stop_parking(MvkConnection *c)
{
    MvkWsi *w = c->wsi;
    pthread_mutex_lock(&w->park_lock);
    w->park_stop = true;
    pthread_cond_broadcast(&w->park_cond);
    bool running = w->park_running;
    pthread_mutex_unlock(&w->park_lock);
    if (running)
        pthread_join(w->park_thread, nullptr);
    w->park_running = false;
    for (int i = 0; i < MAX_PARKED; i++) {
        if (w->parked[i].presenter)
            presenter_put(c, w->parked[i].presenter);
        w->parked[i].presenter = nullptr;
        if (w->hide_parked[i])
            presenter_put(c, w->hide_parked[i]);
        w->hide_parked[i] = nullptr;
    }
}

static void presenter_try_reshow(Presenter *p);

void mime_vk_window_lost(uint32_t id)
{
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        p->generation++;
        p->attached = false;
        p->hidden = false;
        p->keep_images = false;
        p->needs_reshow = false;
        /* the presenting thread's last present may still use the host swapchain: its frames go idle first. a
         * device-wide wait here can poll on the display and needs this thread, which is the event loop. */
        if (p->surface || has_window_images(p))
            drop_surface(p->conn, p);
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
}

void mime_vk_window_hidden(uint32_t id)
{
    Presenter *to_hide[MAX_PRESENTERS];
    int count = 0;
    uint64_t until = mime_now_ns() + HIDE_NS;
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        p->hidden = true;
        p->keep_images = false;
        p->needs_reshow = true;
        /* The caller can still leave the Wayland surface mapped while an
         * already dispatched FIFO present waits for its frame callback. */
        finish_fifo_present(p->conn, p);
        __atomic_store_n(&p->hide_until, until, __ATOMIC_RELEASE);
        if (has_window_images(p) && !p->hide_scheduled) {
            p->hide_scheduled = true;
            p->refs++;
            to_hide[count++] = p;
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    for (int i = 0; i < count; i++)
        presenter_hide_park(to_hide[i]->conn, to_hide[i]);
}

void mime_vk_window_minimized(uint32_t id)
{
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        p->hidden = true;
        p->keep_images = true;
        p->needs_reshow = true;
        finish_fifo_present(p->conn, p);
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
}

void mime_vk_window_shown(uint32_t id)
{
    Presenter *to_show[MAX_PRESENTERS];
    int count = 0;
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        p->hidden = false;
        p->keep_images = false;
        if (p->needs_reshow && p->shown_from && p->last_queue) {
            p->refs++;
            to_show[count++] = p;
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    for (int i = 0; i < count; i++) {
        presenter_try_reshow(to_show[i]);
        presenter_put(to_show[i]->conn, to_show[i]);
    }
}

void mime_vk_window_reshow(uint32_t id)
{
    Presenter *to_show[MAX_PRESENTERS];
    int count = 0;
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        if (!p->hidden && p->shown_from && p->last_queue) {
            p->needs_reshow = true;
            p->refs++;
            to_show[count++] = p;
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    for (int i = 0; i < count; i++) {
        presenter_try_reshow(to_show[i]);
        presenter_put(to_show[i]->conn, to_show[i]);
    }
}

/* takes the host window from the ui and makes the surface, outside the presenter's lock. */
static VkResult presenter_attach(MvkConnection *c, Presenter *p, MimeRect area, uint32_t order)
{
    pthread_mutex_lock(&p->lock);
    uint32_t generation = p->generation;
    bool need = !p->surface;
    pthread_mutex_unlock(&p->lock);
    if (!need)
        return VK_SUCCESS;
    MimeUiNative native;
    if (!mime_ui_vk_attach(p->window, p->source, area, order, &native))
        return VK_NOT_READY;
    pthread_mutex_lock(&p->lock);
    /* one detach answers the presenter's attaches. */
    if (p->attached)
        mime_ui_vk_detach(p->window, p->source);
    p->attached = true;
    VkResult result = p->surface ? VK_SUCCESS : VK_NOT_READY;
    if (p->generation == generation && !p->surface) {
        MvkWsi *w = c->wsi;
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
#ifdef __APPLE__
        if (native.metal && w->CreateMetalSurface) {
            VkMetalSurfaceCreateInfoEXT info = {VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT, nullptr, 0,
                                                native.surface};
            result = w->CreateMetalSurface(c->instance, &info, nullptr, &p->surface);
        } else
#endif
        if (native.x11 && w->CreateXlibSurface) {
            VkXlibSurfaceCreateInfoKHR info = {VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR, nullptr, 0, native.display,
                                               (Window)native.window};
            result = w->CreateXlibSurface(c->instance, &info, nullptr, &p->surface);
        } else if (!native.x11 && w->CreateWaylandSurface) {
            VkWaylandSurfaceCreateInfoKHR info = {VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR, nullptr, 0,
                                                  native.display, native.surface};
            result = w->CreateWaylandSurface(c->instance, &info, nullptr, &p->surface);
            p->wayland_surface = result == VK_SUCCESS;
        }
        if (result != VK_SUCCESS) {
            mime_warn("vulkan: cannot make a surface on window %#x (%d)", p->window, (int)result);
            p->surface = VK_NULL_HANDLE;
        } else {
            mvk_instance_presented(c);
        }
    }
    pthread_mutex_unlock(&p->lock);
    return result;
}

static VkSurfaceFormatKHR pick_format(MvkConnection *c, Presenter *p, bool srgb, bool deep)
{
    VkSurfaceFormatKHR formats[64];
    uint32_t n = 64;
    if (c->wsi->SurfaceFormats(c->physical_device, p->surface, &n, formats) < 0 || !n)
        return (VkSurfaceFormatKHR){VK_FORMAT_UNDEFINED};
    /* HDR10 first, which every compositor that shows high dynamic range takes. */
    for (uint32_t want = SPACE_PQ; deep && want >= SPACE_SCRGB; want--)
        for (uint32_t i = 0; i < n; i++)
            if (space_of(formats[i].format, formats[i].colorSpace) == want)
                return formats[i];
    static const VkFormat linear[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
    static const VkFormat encoded[] = {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB};
    const VkFormat *want = srgb ? encoded : linear;
    for (int k = 0; k < 2; k++)
        for (uint32_t i = 0; i < n; i++)
            if (formats[i].format == want[k] && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
                return formats[i];
    return formats[0];
}

static VkPresentModeKHR pick_mode(MvkConnection *c, Presenter *p, VkPresentModeKHR want)
{
    VkPresentModeKHR modes[16];
    uint32_t n = 16;
    if (c->wsi->SurfacePresentModes(c->physical_device, p->surface, &n, modes) < 0)
        n = 0;
    VkPresentModeKHR order[3] = {want, VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_FIFO_KHR};
    /* without tearing, mailbox comes closest to immediate; others fall back to fifo. */
    if (want != VK_PRESENT_MODE_IMMEDIATE_KHR)
        order[1] = VK_PRESENT_MODE_FIFO_KHR;
    for (int k = 0; k < 3; k++)
        for (uint32_t i = 0; i < n; i++)
            if (modes[i] == order[k])
                return modes[i];
    return VK_PRESENT_MODE_FIFO_KHR;
}

static VkResult make_swapchain(MvkConnection *c, Presenter *p, VkQueue queue, VkExtent2D want, bool srgb,
                           VkPresentModeKHR mode, bool premultiplied, bool deep, bool opaque, bool strict)
{
    MvkWsi *w = c->wsi;
    VkSurfaceCapabilitiesKHR caps;
    VkResult caps_result = w->SurfaceCapabilities(c->physical_device, p->surface, &caps);
    if (caps_result != VK_SUCCESS)
        return caps_result;
    if (strict && premultiplied && !(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkExtent2D extent = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : want;
    extent.width = MIME_MIN(MIME_MAX(extent.width, caps.minImageExtent.width), caps.maxImageExtent.width);
    extent.height = MIME_MIN(MIME_MAX(extent.height, caps.minImageExtent.height), caps.maxImageExtent.height);
    if (!extent.width || !extent.height)
        return VK_NOT_READY;
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkSurfaceFormatKHR format = pick_format(c, p, srgb, deep);
    if (format.format == VK_FORMAT_UNDEFINED)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    uint32_t count = caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount)
        count = caps.maxImageCount;
    if (count > MAX_HOST_IMAGES)
        count = MAX_HOST_IMAGES;
    VkPresentModeKHR selected_mode = pick_mode(c, p, mode);
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (premultiplied && (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR))
        alpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    else
        premultiplied = false;
    /* a layer lies among the others of its window, and its surface may be larger than what the window shows of it. */
    bool opaque_fast = opaque && !premultiplied && !space_of(format.format, format.colorSpace) &&
                       (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
    bool masked = !opaque_fast && !premultiplied && p->source && !p->mask.broken &&
                  !space_of(format.format, format.colorSpace) &&
                  (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) &&
                  (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    if (masked)
        alpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    if (strict && !(caps.supportedCompositeAlpha & alpha))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!(caps.supportedCompositeAlpha & alpha))
        alpha = (VkCompositeAlphaFlagBitsKHR)(caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
    /* the old swapchain goes first when both would not fit. */
    VkDeviceSize image_bytes = (VkDeviceSize)extent.width * extent.height *
                               (format.format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4);
    uint32_t baseline_count = count;
    if (w->mailbox_extra_images && selected_mode == VK_PRESENT_MODE_MAILBOX_KHR) {
        uint32_t limit = caps.maxImageCount ? MIME_MIN(caps.maxImageCount, MAX_HOST_IMAGES) : MAX_HOST_IMAGES;
        uint32_t extra_count = MIME_MIN(count + 2, limit);
        if (extra_count > count && mvk_budget_fits(c, image_bytes * extra_count))
            count = extra_count;
    }
    VkDeviceSize bytes = image_bytes * count;
    finish_fifo_present(c, p);
    if (p->swapchain && !mvk_budget_fits(c, bytes)) {
        MvkQueueGuard guard = MvkQueueEnter(c, queue);
        c->fn.vkQueueWaitIdle(queue);
        MvkQueueLeave(&guard);
        drop_swapchain(c, p);
    }
    if (!p->swapchain && !mvk_budget_fits(c, bytes))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkSwapchainCreateInfoKHR info = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = p->surface,
        .minImageCount = count,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform,
        .compositeAlpha = alpha,
        .presentMode = selected_mode,
        .clipped = VK_TRUE,
        .oldSwapchain = p->swapchain,
    };
    VkSwapchainKHR swapchain;
    pthread_rwlock_wrlock(&g_swapchain_lock);
    VkResult r = w->CreateSwapchain(c->device, &info, nullptr, &swapchain);
    pthread_rwlock_unlock(&g_swapchain_lock);
    /* the old swapchain, retired by the new one, goes once no work uses it, even if replacement failed. */
    if (p->swapchain) {
        MvkQueueGuard guard = MvkQueueEnter(c, queue);
        c->fn.vkQueueWaitIdle(queue);
        MvkQueueLeave(&guard);
        drop_swapchain(c, p);
    }
    if (r != VK_SUCCESS) {
        if (count != baseline_count) {
            /* The failed creation retired the old chain. Retry at the original
             * count before giving up, with no old handle left to pass in. */
            info.minImageCount = baseline_count;
            info.oldSwapchain = VK_NULL_HANDLE;
            pthread_rwlock_wrlock(&g_swapchain_lock);
            r = w->CreateSwapchain(c->device, &info, nullptr, &swapchain);
            pthread_rwlock_unlock(&g_swapchain_lock);
        }
    }
    if (r != VK_SUCCESS) {
        mime_warn("vulkan: cannot make a %ux%u swapchain on window %#x (%d)", extent.width, extent.height, p->window,
                  (int)r);
        return r;
    }
    p->min_images = caps.minImageCount;
    p->swapchain = swapchain;
    p->count = MAX_HOST_IMAGES;
    r = w->GetSwapchainImages(c->device, swapchain, &p->count, p->images);
    if (r != VK_SUCCESS || !p->count || p->count > MAX_HOST_IMAGES) {
        p->count = 0;
        drop_swapchain(c, p);
        return r < 0 ? r : VK_ERROR_INITIALIZATION_FAILED;
    }
    for (uint32_t i = 0; i < p->count; i++) {
        p->done[i] = new_semaphore(c);
        if (!p->done[i]) {
            drop_swapchain(c, p);
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    p->format = format.format;
    p->srgb = srgb;
    p->premultiplied = premultiplied;
    p->masked = masked;
    p->opaque_wanted = opaque;
    p->opaque_fast = opaque_fast;
    p->space = space_of(format.format, format.colorSpace);
    p->deep_wanted = deep;
    p->extent = extent;
    p->wanted_mode = mode;
    p->actual_mode = info.presentMode;
    const char *audit = getenv("MIME_VK_WSI_AUDIT");
    if (audit && !strcmp(audit, "1"))
        mime_info("vulkan: wsi-mode window=%u owner=%llu requested=%u actual=%u extent=%ux%u alpha=%u masked=%u opaque_fast=%u opaque_wanted=%u alpha_caps=%u images=%u requested_images=%u baseline_images=%u",
                  p->window, (unsigned long long)p->owner, (unsigned)mode, (unsigned)info.presentMode,
                  extent.width, extent.height, (unsigned)alpha, masked, opaque_fast, opaque, caps.supportedCompositeAlpha,
                  p->count, info.minImageCount, baseline_count);
    if (w->mailbox_coalesce) {
        pthread_mutex_lock(&w->lock);
        p->mailbox_ready_floor = w->ready_value;
        pthread_mutex_unlock(&w->lock);
    }
    p->stale = false;
    return VK_SUCCESS;
}

static bool fill_frames(MvkConnection *c, Presenter *p, uint32_t count)
{
    for (; p->frame_capacity < count; p->frame_capacity++) {
        Frame *f = &p->frames[p->frame_capacity];
        VkCommandBufferAllocateInfo alloc = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, p->pool,
                                             VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        if (!f->cmd && c->fn.vkAllocateCommandBuffers(c->device, &alloc, &f->cmd) != VK_SUCCESS)
            return false;
        if (!f->fence) {
            VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
            if (c->fn.vkCreateFence(c->device, &fi, nullptr, &f->fence) != VK_SUCCESS)
                return false;
        }
        if (!f->acquired && !(f->acquired = new_semaphore(c)))
            return false;
    }
    return true;
}

static void make_gpu_pool(MvkConnection *c, Presenter *p, uint32_t family)
{
    VkQueueFamilyProperties families[32];
    uint32_t count = MIME_ARRAY_COUNT(families);
    c->fn.vkGetPhysicalDeviceQueueFamilyProperties(c->physical_device, &count, families);
    VkPhysicalDeviceProperties props;
    c->fn.vkGetPhysicalDeviceProperties(c->physical_device, &props);
    uint32_t bits = family < count ? families[family].timestampValidBits : 0;
    double period = props.limits.timestampPeriod;
    if (!mime_vk_timestamp_supported(bits, period) || !c->fn.vkCmdWriteTimestamp ||
        !c->fn.vkGetQueryPoolResults) {
        MhpCount(c->profile, "wsi_gpu_family_unsupported", 1);
        return;
    }
    VkQueryPoolCreateInfo info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                  .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                  .queryCount = GPU_PROFILE_QUERIES * EXPERIMENT_FRAMES };
    if (c->fn.vkCreateQueryPool(c->device, &info, nullptr, &p->gpu_pool) != VK_SUCCESS) {
        MhpCount(c->profile, "wsi_gpu_pool_failed", 1);
        return;
    }
    p->gpu_bits = bits;
    p->gpu_period = period;
    mime_info("vulkan: wsi gpu profile family=%u valid_bits=%u timestampPeriod=%.9g ns every=%u",
              family, bits, period, GPU_PROFILE_PERIOD);
}

static bool make_frames(MvkConnection *c, Presenter *p, uint32_t family)
{
    if (p->pool && p->pool_family == family)
        return fill_frames(c, p, FRAMES);
    wait_frames(c, p);
    if (p->pool)
        c->fn.vkDestroyCommandPool(c->device, p->pool, nullptr);
    p->pool = VK_NULL_HANDLE;
    if (p->gpu_pool) {
        c->fn.vkDestroyQueryPool(c->device, p->gpu_pool, nullptr);
        p->gpu_pool = VK_NULL_HANDLE;
    }
    p->gpu_frames = 0;
    p->frame = p->frame_capacity = 0;
    p->extra_frames_failed = false;
    for (uint32_t i = 0; i < EXPERIMENT_FRAMES; i++)
        p->frames[i].cmd = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    if (c->fn.vkCreateCommandPool(c->device, &info, nullptr, &p->pool) != VK_SUCCESS)
        return false;
    p->pool_family = family;
    if (c->wsi->gpu_profile)
        make_gpu_pool(c, p, family);
    return fill_frames(c, p, FRAMES);
}

/* the image of the guest surface, and the buffer it is uploaded through. */
static bool make_gdi(MvkConnection *c, Presenter *p, uint32_t width, uint32_t height, VkFormat format)
{
    if (p->gdi && p->gdi_width == width && p->gdi_height == height && p->gdi_format == format)
        return true;
    wait_frames(c, p);
    drop_gdi(c, p);
    VkImageCreateInfo ii = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (c->fn.vkCreateImage(c->device, &ii, nullptr, &p->gdi) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    c->fn.vkGetImageMemoryRequirements(c->device, p->gdi, &req);
    int32_t type = memory_type(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
    if (type < 0 || c->fn.vkAllocateMemory(c->device, &alloc, nullptr, &p->gdi_memory) != VK_SUCCESS ||
        c->fn.vkBindImageMemory(c->device, p->gdi, p->gdi_memory, 0) != VK_SUCCESS)
        return false;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, (VkDeviceSize)width * height * 4,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if (c->fn.vkCreateBuffer(c->device, &bi, nullptr, &p->staging) != VK_SUCCESS)
        return false;
    c->fn.vkGetBufferMemoryRequirements(c->device, p->staging, &req);
    type = memory_type(c, req.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    alloc = (VkMemoryAllocateInfo){VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
    if (type < 0 || c->fn.vkAllocateMemory(c->device, &alloc, nullptr, &p->staging_memory) != VK_SUCCESS ||
        c->fn.vkBindBufferMemory(c->device, p->staging, p->staging_memory, 0) != VK_SUCCESS ||
        c->fn.vkMapMemory(c->device, p->staging_memory, 0, VK_WHOLE_SIZE, 0, (void **)&p->staging_map) != VK_SUCCESS)
        return false;
    p->gdi_width = width;
    p->gdi_height = height;
    p->gdi_format = format;
    return true;
}

/* allocates a guest-sized image to retain the last present; false on failure. */
static bool make_last(MvkConnection *c, Presenter *p, VkExtent2D extent, VkFormat format)
{
    if (p->last && p->last_extent.width == extent.width && p->last_extent.height == extent.height &&
        p->last_format == format)
        return true;
    wait_frames(c, p);
    if (p->last)
        c->fn.vkDestroyImage(c->device, p->last, nullptr);
    if (p->last_memory)
        c->fn.vkFreeMemory(c->device, p->last_memory, nullptr);
    p->last = VK_NULL_HANDLE;
    p->last_memory = VK_NULL_HANDLE;
    p->last_valid = false;
    p->readback_serial = 0;
    VkImageCreateInfo ii = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (c->fn.vkCreateImage(c->device, &ii, nullptr, &p->last) != VK_SUCCESS) {
        p->last = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req;
    c->fn.vkGetImageMemoryRequirements(c->device, p->last, &req);
    int32_t type = memory_type(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
    VkResult made = type < 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                             : c->fn.vkAllocateMemory(c->device, &alloc, nullptr, &p->last_memory);
    /* a game that fills its video memory budget leaves no room for the copy, which system memory holds as well. */
    if (made != VK_SUCCESS && (type = system_memory_type(c, req.memoryTypeBits)) >= 0) {
        alloc.memoryTypeIndex = (uint32_t)type;
        made = c->fn.vkAllocateMemory(c->device, &alloc, nullptr, &p->last_memory);
    }
    if (made != VK_SUCCESS || c->fn.vkBindImageMemory(c->device, p->last, p->last_memory, 0) != VK_SUCCESS) {
        c->fn.vkDestroyImage(c->device, p->last, nullptr);
        if (p->last_memory)
            c->fn.vkFreeMemory(c->device, p->last_memory, nullptr);
        p->last = VK_NULL_HANDLE;
        p->last_memory = VK_NULL_HANDLE;
        return false;
    }
    p->last_extent = extent;
    p->last_format = format;
    return true;
}

/* ------------------------------------------------------------------ the display's gamma. */

static void barrier(MvkConnection *c, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                    VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                    VkPipelineStageFlags dst_stage);

/* the unorm twin of a format the pass reads raw, undefined for those it leaves alone. */
static VkFormat unorm_of(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
        return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R8G8B8A8_UNORM:
        return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
        return f;
    default:
        return VK_FORMAT_UNDEFINED;
    }
}

static void gamma_drop_pipeline(MvkConnection *c, GammaPass *g)
{
    if (g->pipeline)
        c->fn.vkDestroyPipeline(c->device, g->pipeline, nullptr);
    if (g->pass)
        c->fn.vkDestroyRenderPass(c->device, g->pass, nullptr);
    g->pipeline = VK_NULL_HANDLE;
    g->pass = VK_NULL_HANDLE;
    g->format = VK_FORMAT_UNDEFINED;
}

static void gamma_drop_compose(MvkConnection *c, GammaPass *g)
{
    if (g->compose_view)
        c->fn.vkDestroyImageView(c->device, g->compose_view, nullptr);
    if (g->compose)
        c->fn.vkDestroyImage(c->device, g->compose, nullptr);
    if (g->compose_memory)
        c->fn.vkFreeMemory(c->device, g->compose_memory, nullptr);
    g->compose_view = VK_NULL_HANDLE;
    g->compose = VK_NULL_HANDLE;
    g->compose_memory = VK_NULL_HANDLE;
    g->compose_extent = (VkExtent2D){0, 0};
}

static void gamma_destroy(MvkConnection *c, Presenter *p)
{
    GammaPass *g = &p->gamma;
    gamma_drop_views(c, p);
    gamma_drop_pipeline(c, g);
    gamma_drop_compose(c, g);
    if (g->ramp_view)
        c->fn.vkDestroyImageView(c->device, g->ramp_view, nullptr);
    if (g->ramp)
        c->fn.vkDestroyImage(c->device, g->ramp, nullptr);
    if (g->ramp_memory)
        c->fn.vkFreeMemory(c->device, g->ramp_memory, nullptr);
    if (g->staging)
        c->fn.vkDestroyBuffer(c->device, g->staging, nullptr);
    if (g->staging_memory)
        c->fn.vkFreeMemory(c->device, g->staging_memory, nullptr);
    if (g->sampler)
        c->fn.vkDestroySampler(c->device, g->sampler, nullptr);
    if (g->pool)
        c->fn.vkDestroyDescriptorPool(c->device, g->pool, nullptr);
    if (g->layout)
        c->fn.vkDestroyPipelineLayout(c->device, g->layout, nullptr);
    if (g->set_layout)
        c->fn.vkDestroyDescriptorSetLayout(c->device, g->set_layout, nullptr);
    memset(g, 0, sizeof(*g));
}

static bool gamma_image(MvkConnection *c, VkImageCreateInfo *info, VkImage *image, VkDeviceMemory *memory,
                        VkFormat view_format, VkImageView *view)
{
    if (c->fn.vkCreateImage(c->device, info, nullptr, image) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    c->fn.vkGetImageMemoryRequirements(c->device, *image, &req);
    int32_t type = memory_type(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
    if (type < 0 || c->fn.vkAllocateMemory(c->device, &alloc, nullptr, memory) != VK_SUCCESS ||
        c->fn.vkBindImageMemory(c->device, *image, *memory, 0) != VK_SUCCESS)
        return false;
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = *image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = view_format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    return c->fn.vkCreateImageView(c->device, &vi, nullptr, view) == VK_SUCCESS;
}

typedef struct GammaPush {
    uint32_t srgb;
    int32_t pad[3];
    int32_t lit[4];
} GammaPush;

/* layouts, sampler, ramp image and staging buffer live with the presenter. */
static bool gamma_base(MvkConnection *c, GammaPass *g)
{
    if (g->set)
        return true;
    VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo sli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, bindings};
    if (c->fn.vkCreateDescriptorSetLayout(c->device, &sli, nullptr, &g->set_layout) != VK_SUCCESS)
        return false;
    VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(GammaPush)};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &g->set_layout, 1,
                                      &push};
    if (c->fn.vkCreatePipelineLayout(c->device, &pli, nullptr, &g->layout) != VK_SUCCESS)
        return false;
    VkSamplerCreateInfo si = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (c->fn.vkCreateSampler(c->device, &si, nullptr, &g->sampler) != VK_SUCCESS)
        return false;
    VkImageCreateInfo ri = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_UNORM,
        .extent = {256, 1, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (!gamma_image(c, &ri, &g->ramp, &g->ramp_memory, VK_FORMAT_R16G16B16A16_UNORM, &g->ramp_view))
        return false;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 256 * 8, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             VK_SHARING_MODE_EXCLUSIVE};
    if (c->fn.vkCreateBuffer(c->device, &bi, nullptr, &g->staging) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    c->fn.vkGetBufferMemoryRequirements(c->device, g->staging, &req);
    int32_t type = memory_type(c, req.memoryTypeBits,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
    if (type < 0 || c->fn.vkAllocateMemory(c->device, &alloc, nullptr, &g->staging_memory) != VK_SUCCESS ||
        c->fn.vkBindBufferMemory(c->device, g->staging, g->staging_memory, 0) != VK_SUCCESS ||
        c->fn.vkMapMemory(c->device, g->staging_memory, 0, VK_WHOLE_SIZE, 0, (void **)&g->staging_map) != VK_SUCCESS)
        return false;
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &size};
    if (c->fn.vkCreateDescriptorPool(c->device, &dpi, nullptr, &g->pool) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo dsi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g->pool, 1,
                                       &g->set_layout};
    return c->fn.vkAllocateDescriptorSets(c->device, &dsi, &g->set) == VK_SUCCESS;
}

/* a render pass over one image of format f, left in the given layout. it keeps what the image has when asked. */
static bool make_pass_of(MvkConnection *c, VkFormat f, VkImageLayout final, bool keep, VkRenderPass *pass)
{
    VkAttachmentDescription attachment = {0, f, VK_SAMPLE_COUNT_1_BIT,
                                          keep ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                          keep ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                                          final};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    .colorAttachmentCount = 1,
                                    .pColorAttachments = &ref};
    VkSubpassDependency dependency = {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
    VkRenderPassCreateInfo rpi = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0, 1, &attachment, 1, &subpass, 1,
                                  &dependency};
    return c->fn.vkCreateRenderPass(c->device, &rpi, nullptr, pass) == VK_SUCCESS;
}

static bool make_pass(MvkConnection *c, VkFormat f, VkImageLayout final, VkRenderPass *pass)
{
    return make_pass_of(c, f, final, false, pass);
}

/* a pipeline that draws one triangle over the whole pass, into the channels of the mask. */
static bool make_pipeline_of(MvkConnection *c, VkRenderPass pass, VkPipelineLayout layout, const uint32_t *vs,
                             size_t vs_size, const uint32_t *fs, size_t fs_size, VkColorComponentFlags channels,
                             VkPipeline *pipeline)
{
    VkShaderModule modules[2] = {};
    VkShaderModuleCreateInfo vmi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, vs_size, vs};
    VkShaderModuleCreateInfo fmi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, fs_size, fs};
    bool ok = c->fn.vkCreateShaderModule(c->device, &vmi, nullptr, &modules[0]) == VK_SUCCESS &&
              c->fn.vkCreateShaderModule(c->device, &fmi, nullptr, &modules[1]) == VK_SUCCESS;
    if (ok) {
        VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, modules[0],
             "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, modules[1],
             "main", nullptr},
        };
        VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                           nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0,
                                                      1, nullptr, 1, nullptr};
        VkPipelineRasterizationStateCreateInfo raster = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .lineWidth = 1.0f,
        };
        VkPipelineMultisampleStateCreateInfo multisample = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        VkPipelineColorBlendAttachmentState blend = {.colorWriteMask = channels};
        VkPipelineColorBlendStateCreateInfo blending = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                        .attachmentCount = 1,
                                                        .pAttachments = &blend};
        VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2,
                                                    dynamic_states};
        VkGraphicsPipelineCreateInfo gpi = {
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .stageCount = 2,
            .pStages = stages,
            .pVertexInputState = &vertex,
            .pInputAssemblyState = &assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &raster,
            .pMultisampleState = &multisample,
            .pColorBlendState = &blending,
            .pDynamicState = &dynamic,
            .layout = layout,
            .renderPass = pass,
        };
        ok = c->fn.vkCreateGraphicsPipelines(c->device, VK_NULL_HANDLE, 1, &gpi, nullptr, pipeline) == VK_SUCCESS;
    }
    for (int i = 0; i < 2; i++)
        if (modules[i])
            c->fn.vkDestroyShaderModule(c->device, modules[i], nullptr);
    return ok;
}

static bool make_pipeline(MvkConnection *c, VkRenderPass pass, VkPipelineLayout layout, const uint32_t *vs,
                          size_t vs_size, const uint32_t *fs, size_t fs_size, VkPipeline *pipeline)
{
    return make_pipeline_of(c, pass, layout, vs, vs_size, fs, fs_size, 0xF, pipeline);
}

/* the pass, the pipeline and the views that make a part of the swapchain's images opaque. */
static bool mask_prepare(MvkConnection *c, Presenter *p)
{
    MaskPass *m = &p->mask;
    if (!p->masked || m->broken)
        return false;
    bool ok = true;
    if (!m->pipeline || m->format != p->format) {
        wait_frames(c, p);
        mask_destroy(c, p);
        const uint32_t *vs, *fs;
        size_t vs_size, fs_size;
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ok = mime_opaque_shaders(&vs, &vs_size, &fs, &fs_size) &&
             c->fn.vkCreatePipelineLayout(c->device, &pli, nullptr, &m->layout) == VK_SUCCESS &&
             make_pass_of(c, p->format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, true, &m->pass) &&
             make_pipeline_of(c, m->pass, m->layout, vs, vs_size, fs, fs_size, VK_COLOR_COMPONENT_A_BIT, &m->pipeline);
        m->format = p->format;
    }
    if (ok && m->views_of != p->swapchain) {
        mask_drop_views(c, p);
        for (uint32_t i = 0; i < p->count && ok; i++) {
            VkImageViewCreateInfo vi = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = p->images[i],
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = p->format,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            };
            ok = c->fn.vkCreateImageView(c->device, &vi, nullptr, &m->views[i]) == VK_SUCCESS;
            VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, m->pass, 1, &m->views[i],
                                          p->extent.width, p->extent.height, 1};
            ok = ok && c->fn.vkCreateFramebuffer(c->device, &fi, nullptr, &m->framebuffers[i]) == VK_SUCCESS;
        }
        m->views_of = p->swapchain;
    }
    if (!ok) {
        /* the next swapchain is opaque again, and so is this one's surface with whatever alpha a frame has. */
        mime_warn("vulkan: no mask pass on window %#x", p->window);
        mask_destroy(c, p);
        m->broken = true;
        p->stale = true;
    }
    return ok;
}

/* the part of the frame the window shows made opaque, in the pass that leaves the image ready to present. */
static void mask_record(MvkConnection *c, Presenter *p, VkCommandBuffer cmd, uint32_t target, VkRect2D part)
{
    MaskPass *m = &p->mask;
    barrier(c, cmd, p->images[target], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VkRenderPassBeginInfo begin = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, m->pass, m->framebuffers[target],
                                   {{0, 0}, p->extent}, 0, nullptr};
    c->fn.vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    if (part.extent.width && part.extent.height) {
        c->fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m->pipeline);
        VkViewport viewport = {0, 0, (float)p->extent.width, (float)p->extent.height, 0, 1};
        c->fn.vkCmdSetViewport(cmd, 0, 1, &viewport);
        c->fn.vkCmdSetScissor(cmd, 0, 1, &part);
        c->fn.vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    c->fn.vkCmdEndRenderPass(cmd);
}

/* the render pass and pipeline that write a swapchain image of format f. */
static bool gamma_pipeline(MvkConnection *c, GammaPass *g, VkFormat f)
{
    if (g->pipeline && g->format == f)
        return true;
    gamma_drop_pipeline(c, g);
    const uint32_t *vs, *fs;
    size_t vs_size, fs_size;
    if (!mime_gamma_shaders(&vs, &vs_size, &fs, &fs_size) ||
        !make_pass(c, f, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, &g->pass) ||
        !make_pipeline(c, g->pass, g->layout, vs, vs_size, fs, fs_size, &g->pipeline))
        return false;
    g->format = f;
    return true;
}

/* the image frames are composed in, the swapchain's size and format, read raw through a unorm view. */
static bool gamma_compose(MvkConnection *c, Presenter *p)
{
    GammaPass *g = &p->gamma;
    if (g->compose && g->compose_extent.width == p->extent.width && g->compose_extent.height == p->extent.height &&
        g->compose_format == p->format)
        return true;
    gamma_drop_compose(c, g);
    VkImageCreateInfo ii = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = p->format,
        .extent = {p->extent.width, p->extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (!gamma_image(c, &ii, &g->compose, &g->compose_memory, unorm_of(p->format), &g->compose_view))
        return false;
    g->compose_extent = p->extent;
    g->compose_format = p->format;
    VkDescriptorImageInfo images[2] = {
        {g->sampler, g->compose_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {g->sampler, g->ramp_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet writes[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g->set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         &images[0], nullptr, nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g->set, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         &images[1], nullptr, nullptr},
    };
    c->fn.vkUpdateDescriptorSets(c->device, 2, writes, 0, nullptr);
    return true;
}

static bool gamma_views(MvkConnection *c, Presenter *p)
{
    GammaPass *g = &p->gamma;
    if (g->views_of == p->swapchain)
        return true;
    gamma_drop_views(c, p);
    for (uint32_t i = 0; i < p->count; i++) {
        VkImageViewCreateInfo vi = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = p->images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = p->format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        if (c->fn.vkCreateImageView(c->device, &vi, nullptr, &g->views[i]) != VK_SUCCESS)
            return false;
        VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, g->pass, 1, &g->views[i],
                                      p->extent.width, p->extent.height, 1};
        if (c->fn.vkCreateFramebuffer(c->device, &fi, nullptr, &g->framebuffers[i]) != VK_SUCCESS)
            return false;
    }
    g->views_of = p->swapchain;
    return true;
}

/* prepares gamma resources and stages any new ramp for this frame. */
static bool gamma_prepare(MvkConnection *c, Presenter *p)
{
    GammaPass *g = &p->gamma;
    uint16_t ramp[3][256];
    uint32_t generation;
    if (p->space || !mime_gamma_ramp(ramp, &generation) || g->broken || unorm_of(p->format) == VK_FORMAT_UNDEFINED)
        return false;
    if (!gamma_base(c, g) || !gamma_pipeline(c, g, p->format) || !gamma_compose(c, p) || !gamma_views(c, p)) {
        mime_warn("vulkan: no gamma pass on window %#x", p->window);
        wait_frames(c, p);
        gamma_destroy(c, p);
        g->broken = true;
        return false;
    }
    if (generation != g->generation || !g->ramp_valid) {
        wait_frames(c, p);
        for (int i = 0; i < 256; i++) {
            g->staging_map[i * 4 + 0] = ramp[0][i];
            g->staging_map[i * 4 + 1] = ramp[1][i];
            g->staging_map[i * 4 + 2] = ramp[2][i];
            g->staging_map[i * 4 + 3] = 0xFFFF;
        }
        g->generation = generation;
        g->ramp_stale = true;
    }
    return true;
}

/* the composed frame drawn through the ramp into the swapchain image, which the render pass leaves ready to present. */
static void gamma_record(MvkConnection *c, Presenter *p, VkCommandBuffer cmd, uint32_t target, VkRect2D lit)
{
    GammaPass *g = &p->gamma;
    if (g->ramp_stale) {
        barrier(c, cmd, g->ramp, g->ramp_valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {256, 1, 1}};
        c->fn.vkCmdCopyBufferToImage(cmd, g->staging, g->ramp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(c, cmd, g->ramp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        g->ramp_stale = false;
        g->ramp_valid = true;
    }
    barrier(c, cmd, g->compose, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    VkRenderPassBeginInfo begin = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, g->pass, g->framebuffers[target],
                                   {{0, 0}, p->extent}, 0, nullptr};
    c->fn.vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    c->fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pipeline);
    c->fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->layout, 0, 1, &g->set, 0, nullptr);
    GammaPush push = {is_srgb(p->format), {}, {lit.offset.x, lit.offset.y, lit.offset.x + (int32_t)lit.extent.width,
                                               lit.offset.y + (int32_t)lit.extent.height}};
    c->fn.vkCmdPushConstants(cmd, g->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    VkViewport viewport = {0, 0, (float)p->extent.width, (float)p->extent.height, 0, 1};
    VkRect2D scissor = {{0, 0}, p->extent};
    c->fn.vkCmdSetViewport(cmd, 0, 1, &viewport);
    c->fn.vkCmdSetScissor(cmd, 0, 1, &scissor);
    c->fn.vkCmdDraw(cmd, 3, 1, 0, 0);
    c->fn.vkCmdEndRenderPass(cmd);
}

/* ------------------------------------------------------------------ high dynamic range. */

static const VkFormat CONVERT_FORMATS[3] = {
    [SPACE_SDR] = VK_FORMAT_B8G8R8A8_UNORM,
    [SPACE_SCRGB] = VK_FORMAT_R16G16B16A16_SFLOAT,
    [SPACE_PQ] = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
};

typedef struct ConvertPush {
    uint32_t source, target;
    float white;
    uint32_t roll;
    int32_t flip; /* the height of an image that has its rows bottom first, else 0. */
} ConvertPush;

static bool convert_make(MvkConnection *c, MvkWsi *w)
{
    const uint32_t *vs, *fs;
    size_t vs_size, fs_size;
    if (!mime_convert_shaders(&vs, &vs_size, &fs, &fs_size))
        return false;
    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                            nullptr};
    VkDescriptorSetLayoutCreateInfo sli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
    if (c->fn.vkCreateDescriptorSetLayout(c->device, &sli, nullptr, &w->convert_set_layout) != VK_SUCCESS)
        return false;
    VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ConvertPush)};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1,
                                      &w->convert_set_layout, 1, &push};
    if (c->fn.vkCreatePipelineLayout(c->device, &pli, nullptr, &w->convert_layout) != VK_SUCCESS)
        return false;
    VkSamplerCreateInfo si = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (c->fn.vkCreateSampler(c->device, &si, nullptr, &w->convert_sampler) != VK_SUCCESS)
        return false;
    for (int i = 0; i < 3; i++)
        if (!make_pass(c, CONVERT_FORMATS[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, &w->convert[i].pass) ||
            !make_pipeline(c, w->convert[i].pass, w->convert_layout, vs, vs_size, fs, fs_size, &w->convert[i].pipeline))
            return false;
    return true;
}

static bool convert_ready(MvkConnection *c, MvkWsi *w)
{
    if (!w)
        return false;
    pthread_mutex_lock(&w->convert_lock);
    if (!w->convert_tried) {
        w->convert_tried = true;
        w->convert_ok = convert_make(c, w);
        if (!w->convert_ok)
            mime_warn("vulkan: no pass for high dynamic range, its swapchains show as they are");
    }
    bool ok = w->convert_ok;
    pthread_mutex_unlock(&w->convert_lock);
    return ok;
}

static void convert_destroy(MvkConnection *c, MvkWsi *w)
{
    for (int i = 0; i < 3; i++) {
        if (w->convert[i].pipeline)
            c->fn.vkDestroyPipeline(c->device, w->convert[i].pipeline, nullptr);
        if (w->convert[i].pass)
            c->fn.vkDestroyRenderPass(c->device, w->convert[i].pass, nullptr);
    }
    if (w->convert_sampler)
        c->fn.vkDestroySampler(c->device, w->convert_sampler, nullptr);
    if (w->convert_layout)
        c->fn.vkDestroyPipelineLayout(c->device, w->convert_layout, nullptr);
    if (w->convert_set_layout)
        c->fn.vkDestroyDescriptorSetLayout(c->device, w->convert_set_layout, nullptr);
}

/* a view and a descriptor set for each image of the swapchain. */
static bool convert_views(MvkConnection *c, MvkWsi *w, Swapchain *s)
{
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, s->count};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, s->count, 1, &size};
    if (c->fn.vkCreateDescriptorPool(c->device, &dpi, nullptr, &s->pool) != VK_SUCCESS)
        return false;
    for (uint32_t i = 0; i < s->count; i++) {
        VkImageViewCreateInfo vi = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = s->images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = s->format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        VkDescriptorSetAllocateInfo dsi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, s->pool, 1,
                                           &w->convert_set_layout};
        if (c->fn.vkCreateImageView(c->device, &vi, nullptr, &s->views[i]) != VK_SUCCESS ||
            c->fn.vkAllocateDescriptorSets(c->device, &dsi, &s->sets[i]) != VK_SUCCESS)
            return false;
        VkDescriptorImageInfo image = {w->convert_sampler, s->views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s->sets[i], 0, 0, 1,
                                      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image, nullptr, nullptr};
        c->fn.vkUpdateDescriptorSets(c->device, 1, &write, 0, nullptr);
    }
    return true;
}

static void convert_drop(MvkConnection *c, ConvertTarget *t)
{
    if (t->framebuffer)
        c->fn.vkDestroyFramebuffer(c->device, t->framebuffer, nullptr);
    if (t->view)
        c->fn.vkDestroyImageView(c->device, t->view, nullptr);
    if (t->image)
        c->fn.vkDestroyImage(c->device, t->image, nullptr);
    if (t->memory)
        c->fn.vkFreeMemory(c->device, t->memory, nullptr);
    *t = (ConvertTarget){};
}

static bool convert_target(MvkConnection *c, Presenter *p, ConvertTarget *t, VkExtent2D extent, uint32_t space)
{
    if (t->framebuffer && t->extent.width == extent.width && t->extent.height == extent.height && t->space == space)
        return true;
    wait_frames(c, p);
    convert_drop(c, t);
    VkImageCreateInfo ii = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = CONVERT_FORMATS[space],
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, c->wsi->convert[space].pass, 1,
                                  &t->view, extent.width, extent.height, 1};
    if (!gamma_image(c, &ii, &t->image, &t->memory, ii.format, &t->view) ||
        c->fn.vkCreateFramebuffer(c->device, &fi, nullptr, &t->framebuffer) != VK_SUCCESS) {
        convert_drop(c, t);
        return false;
    }
    t->extent = extent;
    t->space = space;
    return true;
}

/* draws image index of s as the target's space, which is left to be blitted from. */
static void convert_draw(MvkConnection *c, VkCommandBuffer cmd, Swapchain *s, uint32_t index, ConvertTarget *t,
                         Tone tone)
{
    MvkWsi *w = c->wsi;
    VkRenderPassBeginInfo begin = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, w->convert[t->space].pass,
                                   t->framebuffer, {{0, 0}, t->extent}, 0, nullptr};
    c->fn.vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    c->fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, w->convert[t->space].pipeline);
    c->fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, w->convert_layout, 0, 1, &s->sets[index], 0,
                                  nullptr);
    ConvertPush push = {s->space, t->space, tone.white, tone.roll, s->flip ? (int32_t)s->extent.height : 0};
    c->fn.vkCmdPushConstants(cmd, w->convert_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    VkViewport viewport = {0, 0, (float)t->extent.width, (float)t->extent.height, 0, 1};
    VkRect2D scissor = {{0, 0}, t->extent};
    c->fn.vkCmdSetViewport(cmd, 0, 1, &viewport);
    c->fn.vkCmdSetScissor(cmd, 0, 1, &scissor);
    c->fn.vkCmdDraw(cmd, 3, 1, 0, 0);
    c->fn.vkCmdEndRenderPass(cmd);
    barrier(c, cmd, t->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

/* the guest's image goes back to the layout it presents in, from the one it was read in. */
static void release_source(MvkConnection *c, VkCommandBuffer cmd, VkImage src, bool sampled)
{
    if (sampled)
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_SHADER_READ_BIT, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    else
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_READ_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
}

/* whether a monitor shows high dynamic range, which is what the guest was told, and what that one can show. */
static bool display_hdr(MimeMonitorColor *color)
{
    MimeMonitor monitors[MIME_MAX_MONITORS];
    uint32_t n = mime_ui_get_monitors(monitors, MIME_MAX_MONITORS);
    for (uint32_t i = 0; i < n && i < MIME_MAX_MONITORS; i++)
        if (monitors[i].flags & MIME_MONITOR_HDR) {
            *color = monitors[i].color;
            return true;
        }
    return false;
}

/*
 * scRGB on a monitor of standard range has its white at 1, and Windows cuts what is over. a program told of high
 * dynamic range draws white where the monitor's description put it, and its highlights roll off.
 */
static Tone tone_of(const Swapchain *s, bool told)
{
    bool plain = s->space == SPACE_SCRGB && !told;
    return (Tone){true, plain ? 80.0f : 203.0f, !plain};
}

/* tells the compositor what the frames were made for: the program's word, else the monitor itself. */
static void show_metadata(MvkConnection *c, Presenter *p, Swapchain *s, const MimeMonitorColor *m)
{
    MvkWsi *w = c->wsi;
    if (!p->space || !w->SetHdrMetadata)
        return;
    VkHdrMetadataEXT data;
    memset(&data, 0, sizeof(data));
    pthread_mutex_lock(&w->convert_lock);
    bool given = s->has_metadata;
    if (given)
        data = s->metadata;
    pthread_mutex_unlock(&w->convert_lock);
    if (!given) {
        if (!m->max_nits)
            return;
        data.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
        data.displayPrimaryRed = (VkXYColorEXT){0.708f, 0.292f};
        data.displayPrimaryGreen = (VkXYColorEXT){0.170f, 0.797f};
        data.displayPrimaryBlue = (VkXYColorEXT){0.131f, 0.046f};
        data.whitePoint = (VkXYColorEXT){0.3127f, 0.3290f};
        if (m->red_x && m->green_x && m->blue_x && m->white_x) {
            data.displayPrimaryRed = (VkXYColorEXT){m->red_x / 1e6f, m->red_y / 1e6f};
            data.displayPrimaryGreen = (VkXYColorEXT){m->green_x / 1e6f, m->green_y / 1e6f};
            data.displayPrimaryBlue = (VkXYColorEXT){m->blue_x / 1e6f, m->blue_y / 1e6f};
            data.whitePoint = (VkXYColorEXT){m->white_x / 1e6f, m->white_y / 1e6f};
        }
        data.maxLuminance = m->max_nits / 1e4f;
        data.minLuminance = m->min_nits / 1e4f;
        data.maxContentLightLevel = data.maxLuminance;
        data.maxFrameAverageLightLevel = m->max_frame_nits ? m->max_frame_nits / 1e4f : data.maxLuminance;
    }
    if (p->metadata_set && !memcmp(&p->metadata, &data, sizeof(data)))
        return;
    w->SetHdrMetadata(c->device, 1, &p->swapchain, &data);
    p->metadata = data;
    p->metadata_set = true;
}

/* (swapchain id, twelve floats: red, green, blue and white xy, then max, min, content and frame average nits) */
void mvk_wsi_hdr_metadata(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    Swapchain *s = (Swapchain *)(uintptr_t)mvk_get_handle(d, 0);
    float v[12];
    mvk_get_bytes(d, v, sizeof(v));
    MvkWsi *w = c->wsi;
    if (d->error || !s || !w)
        return;
    pthread_mutex_lock(&w->convert_lock);
    memset(&s->metadata, 0, sizeof(s->metadata));
    s->metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
    s->metadata.displayPrimaryRed = (VkXYColorEXT){v[0], v[1]};
    s->metadata.displayPrimaryGreen = (VkXYColorEXT){v[2], v[3]};
    s->metadata.displayPrimaryBlue = (VkXYColorEXT){v[4], v[5]};
    s->metadata.whitePoint = (VkXYColorEXT){v[6], v[7]};
    s->metadata.maxLuminance = v[8];
    s->metadata.minLuminance = v[9];
    s->metadata.maxContentLightLevel = v[10];
    s->metadata.maxFrameAverageLightLevel = v[11];
    s->has_metadata = v[8] > 0;
    pthread_mutex_unlock(&w->convert_lock);
}

/* ------------------------------------------------------------------ recording. */

static void barrier(MvkConnection *c, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                    VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                    VkPipelineStageFlags dst_stage)
{
    VkImageMemoryBarrier b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS},
    };
    c->fn.vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

typedef struct Box {
    double left, top, right, bottom;
} Box;

/* blits src scaled onto dst, both cut to their images, src upside down when flip. */
static void blit(MvkConnection *c, VkCommandBuffer cmd, VkImage src, VkImageLayout layout,
                 Box s, uint32_t sw, uint32_t sh, VkImage dst,
                 Box d, uint32_t dw, uint32_t dh, bool flip)
{
    if (s.right <= s.left || s.bottom <= s.top || d.right <= d.left || d.bottom <= d.top)
        return;
    double fx = (s.right - s.left) / (d.right - d.left), fy = (s.bottom - s.top) / (d.bottom - d.top);
    /* the source first, moving the destination with it, then the destination. */
    if (s.left < 0) d.left -= s.left / fx, s.left = 0;
    if (s.top < 0) d.top -= s.top / fy, s.top = 0;
    if (s.right > sw) d.right -= (s.right - sw) / fx, s.right = sw;
    if (s.bottom > sh) d.bottom -= (s.bottom - sh) / fy, s.bottom = sh;
    if (d.left < 0) s.left -= d.left * fx, d.left = 0;
    if (d.top < 0) s.top -= d.top * fy, d.top = 0;
    if (d.right > dw) s.right -= (d.right - dw) * fx, d.right = dw;
    if (d.bottom > dh) s.bottom -= (d.bottom - dh) * fy, d.bottom = dh;
    VkImageBlit region = {
        .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .srcOffsets = {{(int32_t)lround(s.left), (int32_t)lround(s.top), 0},
                       {(int32_t)lround(s.right), (int32_t)lround(s.bottom), 1}},
        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .dstOffsets = {{(int32_t)lround(d.left), (int32_t)lround(d.top), 0},
                       {(int32_t)lround(d.right), (int32_t)lround(d.bottom), 1}},
    };
    if (region.srcOffsets[1].x <= region.srcOffsets[0].x || region.srcOffsets[1].y <= region.srcOffsets[0].y ||
        region.dstOffsets[1].x <= region.dstOffsets[0].x || region.dstOffsets[1].y <= region.dstOffsets[0].y)
        return;
    bool same = region.srcOffsets[1].x - region.srcOffsets[0].x == region.dstOffsets[1].x - region.dstOffsets[0].x &&
                region.srcOffsets[1].y - region.srcOffsets[0].y == region.dstOffsets[1].y - region.dstOffsets[0].y;
    if (flip) {
        int32_t top = region.srcOffsets[0].y;
        region.srcOffsets[0].y = (int32_t)sh - region.srcOffsets[1].y;
        region.srcOffsets[1].y = (int32_t)sh - top;
        int32_t t = region.srcOffsets[0].y;
        region.srcOffsets[0].y = region.srcOffsets[1].y;
        region.srcOffsets[1].y = t;
    }
    c->fn.vkCmdBlitImage(cmd, src, layout, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                         &region, same ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
}

/* a blit of which only what lands in a part of the destination is drawn. */
static void blit_in(MvkConnection *c, VkCommandBuffer cmd, VkImage src, VkImageLayout layout,
                    Box s, uint32_t sw, uint32_t sh, VkImage dst,
                    Box d, Box in, uint32_t dw, uint32_t dh, bool flip)
{
    if (s.right <= s.left || s.bottom <= s.top || d.right <= d.left || d.bottom <= d.top)
        return;
    double fx = (s.right - s.left) / (d.right - d.left), fy = (s.bottom - s.top) / (d.bottom - d.top);
    if (d.left < in.left) s.left += (in.left - d.left) * fx, d.left = in.left;
    if (d.top < in.top) s.top += (in.top - d.top) * fy, d.top = in.top;
    if (d.right > in.right) s.right -= (d.right - in.right) * fx, d.right = in.right;
    if (d.bottom > in.bottom) s.bottom -= (d.bottom - in.bottom) * fy, d.bottom = in.bottom;
    blit(c, cmd, src, layout, s, sw, sh, dst, d, dw, dh, flip);
}

/* the window relative guest rect r in host window pixels. */
static Box to_pixels(const MimeUiFrame *f, MimeRect r)
{
    double s = f->scale;
    return (Box){f->origin_x + (r.left - f->host.left) * s, f->origin_y + (r.top - f->host.top) * s,
                 f->origin_x + (r.right - f->host.left) * s, f->origin_y + (r.bottom - f->host.top) * s};
}

static VkResult record(MvkConnection *c, Presenter *p, Frame *f, uint32_t target, Swapchain *s, uint32_t index,
                       const MimeUiFrame *frame, bool upload, bool gamma, bool mask, uint32_t queries, bool snapshot)
{
    VkCommandBuffer cmd = f->cmd;
    uint32_t first = (uint32_t)(f - p->frames) * GPU_PROFILE_QUERIES;
    /* through the ramp, the frame is composed first, after the last frame's pass read it. */
    VkImage dst = gamma ? p->gamma.compose : p->images[target];
    VkResult result = c->fn.vkResetCommandBuffer(cmd, 0);
    if (result != VK_SUCCESS)
        return result;
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    result = c->fn.vkBeginCommandBuffer(cmd, &begin);
    if (result != VK_SUCCESS)
        return result;
    if (queries)
        c->fn.vkCmdResetQueryPool(cmd, p->gpu_pool, first, queries);
    barrier(c, cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            gamma ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT
                  : VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    /* a subsurface is the client area alone; the whole window has its border and frame around it. */
    if (!frame->subsurface) {
        VkClearColorValue black = {{0, 0, 0, 1}};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        c->fn.vkCmdClearColorImage(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
        barrier(c, cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    }

    /* the window's frame, as the guest drew it. */
    if (upload) {
        barrier(c, cmd, p->gdi, p->gdi_valid ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        MimeRect d = p->gdi_valid ? p->shadow_dirty : (MimeRect){0, 0, (int32_t)p->gdi_width, (int32_t)p->gdi_height};
        VkBufferImageCopy copy = {
            .bufferOffset = ((VkDeviceSize)d.top * p->gdi_width + (VkDeviceSize)d.left) * 4,
            .bufferRowLength = p->gdi_width,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageOffset = {d.left, d.top, 0},
            .imageExtent = {(uint32_t)(d.right - d.left), (uint32_t)(d.bottom - d.top), 1},
        };
        c->fn.vkCmdCopyBufferToImage(cmd, p->staging, p->gdi, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(c, cmd, p->gdi, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        p->gdi_valid = true;
    }
    if (p->gdi_valid && !frame->subsurface) {
        MimeRect v = frame->visible;
        blit(c, cmd, p->gdi, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
             (Box){v.left, v.top, v.right, v.bottom}, p->gdi_width, p->gdi_height, dst,
             to_pixels(frame, v), p->extent.width, p->extent.height, false);
        barrier(c, cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    }

    /* the guest's image over the client area. */
    VkImage src = s->images[index], from = src, kept = src;
    VkImageLayout layout = s->guest_rendered ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    bool flip = s->flip;
    if (snapshot) {
        from = p->last;
        layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    } else if (p->tone.on) {
        layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        /* one of high dynamic range is drawn as what the window shows, and as standard range for the copy. */
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        convert_draw(c, cmd, s, index, &p->convert, p->tone);
        from = kept = p->convert.image;
        if (p->space && p->last) {
            convert_draw(c, cmd, s, index, &p->standard, p->tone);
            kept = p->standard.image;
        }
        flip = false;
    } else if (!s->guest_rendered) {
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    Box crop = {0, 0, s->extent.width, s->extent.height}, area;
    Box whole = {0, 0, p->extent.width, p->extent.height}, lit = whole;
    if (frame->subsurface) {
        /* a layer is an area of the window, and the image lies over the part of it the client area takes. */
        area = whole;
        double lw = frame->area.right - frame->area.left, lh = frame->area.bottom - frame->area.top;
        if (lw > 0 && lh > 0) {
            double kx = p->extent.width / lw, ky = p->extent.height / lh;
            /*
             * a surface that composes with alpha is clear past what the window shows of the layer: it may be larger
             * than that, and the layer of another window shows there through the same window.
             */
            const MimeRect *o = &frame->opaque;
            if ((mask || p->premultiplied) && o->right > o->left && o->bottom > o->top) {
                lit = (Box){MIME_MAX(round((o->left - frame->area.left) * kx), 0),
                            MIME_MAX(round((o->top - frame->area.top) * ky), 0),
                            MIME_MIN(round((o->right - frame->area.left) * kx), whole.right),
                            MIME_MIN(round((o->bottom - frame->area.top) * ky), whole.bottom)};
                if (lit.right <= lit.left || lit.bottom <= lit.top)
                    lit = (Box){};
                VkClearColorValue clear = {};
                VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                c->fn.vkCmdClearColorImage(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &all);
                barrier(c, cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT);
            }
            area = (Box){(frame->client.left - frame->area.left) * kx, (frame->client.top - frame->area.top) * ky,
                         (frame->client.right - frame->area.left) * kx, (frame->client.bottom - frame->area.top) * ky};
            /*
             * past a client area that shrank the layer still shows until the window is painted there. windows
             * leaves the last image in it, which the edge of this one stands for: its rows, columns and corners at
             * the ends, drawn out to the ends of the layer.
             */
            if (area.left > 0.5 || area.top > 0.5 || area.right < whole.right - 0.5 || area.bottom < whole.bottom - 0.5) {
                double sw = s->extent.width, sh = s->extent.height;
                double sx[4] = {0, 1, sw - 1, sw}, sy[4] = {0, 1, sh - 1, sh};
                double dx[4] = {0, area.left, area.right, whole.right}, dy[4] = {0, area.top, area.bottom, whole.bottom};
                for (int j = 0; j < 3; j++)
                    for (int i = 0; i < 3; i++)
                        if (i != 1 || j != 1)
                            blit_in(c, cmd, from, layout, (Box){i == 1 ? 0 : sx[i], j == 1 ? 0 : sy[j], i == 1 ? sw : sx[i + 1],
                                                        j == 1 ? sh : sy[j + 1]},
                                    s->extent.width, s->extent.height, dst, (Box){dx[i], dy[j], dx[i + 1], dy[j + 1]},
                                    lit, p->extent.width, p->extent.height, flip);
            }
        }
    } else {
        area = to_pixels(frame, frame->client);
    }
    if (queries)
        c->fn.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, p->gpu_pool, first);
    bool direct_copy = !flip && !p->tone.on && s->format == p->format &&
                       s->extent.width == p->extent.width && s->extent.height == p->extent.height &&
                       area.left > -0.5 && area.left < 0.5 && area.top > -0.5 && area.top < 0.5 &&
                       area.right > p->extent.width - 0.5 && area.right < p->extent.width + 0.5 &&
                       area.bottom > p->extent.height - 0.5 && area.bottom < p->extent.height + 0.5 &&
                       lit.left <= 0.0 && lit.top <= 0.0 && lit.right >= p->extent.width && lit.bottom >= p->extent.height;
    if (direct_copy) {
        VkImageCopy copy = {
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .extent = {s->extent.width, s->extent.height, 1},
        };
        c->fn.vkCmdCopyImage(cmd, from, layout, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    } else {
        blit_in(c, cmd, from, layout, crop, s->extent.width, s->extent.height, dst, area, lit, p->extent.width,
                p->extent.height, flip);
    }
    if (queries)
        c->fn.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, p->gpu_pool, first + 1);
    /* and kept, for captures of the screen. */
    if (p->last && !snapshot) {
        barrier(c, cmd, p->last, p->last_valid ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        blit(c, cmd, kept, layout, (Box){0, 0, s->extent.width, s->extent.height}, s->extent.width, s->extent.height, p->last,
             (Box){0, 0, p->last_extent.width, p->last_extent.height}, p->last_extent.width, p->last_extent.height,
             flip);
        barrier(c, cmd, p->last, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    if (!s->guest_rendered)
        release_source(c, cmd, src, p->tone.on);
    VkRect2D part = {{(int32_t)lit.left, (int32_t)lit.top},
                     {(uint32_t)(lit.right - lit.left), (uint32_t)(lit.bottom - lit.top)}};
    if (gamma)
        gamma_record(c, p, cmd, target, part);
    else if (mask) {
        if (queries == GPU_PROFILE_QUERIES)
            c->fn.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, p->gpu_pool, first + 2);
        mask_record(c, p, cmd, target, part);
        if (queries == GPU_PROFILE_QUERIES)
            c->fn.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, p->gpu_pool, first + 3);
    } else
        barrier(c, cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    return c->fn.vkEndCommandBuffer(cmd);
}

/* ------------------------------------------------------------------ present. */

/* semaphores a submission waits for, the values of timelines among them. */
typedef struct Waits {
    uint32_t count;
    VkSemaphore semaphores[32];
    VkPipelineStageFlags stages[32];
    uint64_t values[32];
} Waits;

static void remember_frame(Presenter *p, Swapchain *s, uint32_t index, MimeRect client, VkQueue queue, bool re_show)
{
    if (!re_show) {
        clear_shown(p);
        p->shown_from = s;
        p->shown_index = index;
        if (s->guest_rendered)
            __atomic_add_fetch(&s->shown_refs[index], 1, __ATOMIC_RELEASE);
    }
    p->last_valid = p->last != VK_NULL_HANDLE;
    p->shown_extent = s->extent;
    p->last_client = client;
    p->last_serial++;
    pthread_mutex_lock(&p->info_lock);
    p->info_valid = true;
    p->info_width = s->extent.width;
    p->info_height = s->extent.height;
    p->info_client = client;
    p->info_serial = p->last_serial;
    pthread_mutex_unlock(&p->info_lock);
    if (!re_show || !p->shown_snapshot)
        p->last_copy_queue = p->last_valid ? queue : VK_NULL_HANDLE;
}

static VkResult submit_locked(MvkConnection *c, VkQueue queue, const VkSubmitInfo *submit, VkFence fence)
{
    MvkQueueGuard guard = MvkQueueEnter(c, queue);
    VkResult r = c->fn.vkQueueSubmit(queue, 1, submit, fence);
    MvkQueueLeave(&guard);
    return r;
}

static void early_acquire_failed(MvkConnection *c, MvkReleaseSync *sync, VkResult result, const char *where)
{
    /* There is no reply to an async acquire. Do not make up a signal for an
     * image that may still be busy; wake the guest through device removal. */
    if (!__atomic_exchange_n(&c->header->lost, 1, __ATOMIC_ACQ_REL)) {
        mime_warn("vulkan: presentation transport failed conn=%u at %s (%d)", c->index, where, (int)result);
        mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
        mime_wake_signal(c->kick);
    }
    if (sync)
        MvkReleaseAbort(sync);
}

static void accept_release(MvkConnection *c, Swapchain *s, uint32_t index, uint64_t ticket)
{
    if (ticket)
        MvkReleaseAccepted(c->wsi->early_acquire, &s->release[index], ticket);
    else
        s->pending[index] = true;
}

/* a present that shows nothing: the guest's waits, and the image released. */
static bool release_only(MvkConnection *c, VkQueue queue, const Waits *waits, Swapchain *s, uint32_t index,
                         uint64_t ticket)
{
    uint64_t none = 0;
    VkTimelineSemaphoreSubmitInfo values = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, waits->count,
                                            waits->values, 1, &none};
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO,
                           c->timelines ? &values : nullptr,
                           waits->count,
                           waits->semaphores,
                           waits->stages,
                           0,
                           nullptr,
                           1,
                           &s->released[index]};
    VkResult r = submit_locked(c, queue, &submit, VK_NULL_HANDLE);
    if (r == VK_SUCCESS) {
        accept_release(c, s, index, ticket);
        return true;
    }
    if (ticket)
        early_acquire_failed(c, c->wsi->early_acquire, r, "release-only submit");
    return false;
}

/* refreshes the presenter's copy of the guest surface, outside its lock. */
static void refresh_shadow(Presenter *p, const MimeUiFrame *frame)
{
    if (!frame->surface_width || !frame->surface_height)
        return;
    if (p->shadow_width != frame->surface_width || p->shadow_height != frame->surface_height) {
        free(p->shadow);
        p->shadow = malloc((size_t)frame->surface_width * frame->surface_height * 4);
        p->shadow_width = p->shadow ? frame->surface_width : 0;
        p->shadow_height = p->shadow ? frame->surface_height : 0;
        p->shadow_has_dirty = false;
    }
    MimeRect d;
    if (p->shadow && mime_ui_vk_copy(p->window, p->shadow, p->shadow_width, p->shadow_height, &d)) {
        if (p->shadow_has_dirty)
            d = (MimeRect){MIME_MIN(d.left, p->shadow_dirty.left), MIME_MIN(d.top, p->shadow_dirty.top),
                           MIME_MAX(d.right, p->shadow_dirty.right), MIME_MAX(d.bottom, p->shadow_dirty.bottom)};
        p->shadow_dirty = d;
        p->shadow_has_dirty = true;
    }
}

enum {
    WSP_SETUP, WSP_RECREATE, WSP_FRAME_FENCE, WSP_ACQUIRE, WSP_RESOURCE_PREP, WSP_RECORD,
    WSP_SUBMIT_SETUP, WSP_QUEUE_LOCK, WSP_SUBMIT, WSP_PRESENT_SETUP, WSP_SWAPCHAIN_LOCK,
    WSP_PRESENT, WSP_FINISH, WSP_TOTAL, WSP_COUNT,
};
static const char *const wsi_show_names[WSP_COUNT] = {
    "wsi_show_setup", "wsi_show_recreate", "wsi_show_frame_fence", "wsi_show_driver_acquire",
    "wsi_show_resource_prep", "wsi_show_record", "wsi_show_submit_setup", "wsi_show_queue_lock",
    "wsi_show_driver_submit", "wsi_show_present_setup", "wsi_show_swapchain_lock",
    "wsi_show_driver_present", "wsi_show_finish", "wsi_show_total",
};
typedef struct WsiShowSample {
    uint64_t begin, last, ticks[WSP_COUNT], first[WSP_COUNT];
    uint32_t stage, acquires, recreates, submits, presents;
    VkResult acquire_result, submit_result, present_result;
    VkQueue queue;
    pthread_mutex_t *queue_mutex;
} WsiShowSample;

/* A worker keeps its correlation id while show_ex runs; reshow and normal jobs
 * use the same measurement boundaries. No queue age is part of service time. */
static _Thread_local uint64_t t_profile_job, t_d11_key;
static _Thread_local PresentJob *t_overlap_job, *t_current_job;

static void report_direct_present_failure(MvkConnection *c, VkResult result)
{
    PresentJob *job = t_current_job;
    if (!job || !job->direct_wait)
        return;
    if (job->d12_slot != MVK_D12_NO_SLOT)
        mvk_d12_submit_failed(c, job->d12_slot, result);
    else if (result == VK_ERROR_DEVICE_LOST)
        early_acquire_failed(c, c->wsi->early_acquire, result, "native present");
}

/* With two acquired images the next FIFO call must be able to make progress.
 * A zero-timeout miss falls back immediately, without holding the queue lock. */
static bool prefetch_fifo(MvkConnection *c, Presenter *p)
{
    VkFenceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    if (c->fn.vkCreateFence(c->device, &info, nullptr, &fence) != VK_SUCCESS)
        return false;
    VkSemaphore sem = new_semaphore(c);
    VkResult r = sem ? c->wsi->AcquireNextImage(c->device, p->swapchain, 0, sem, fence, &p->prefetched_target)
                     : VK_ERROR_OUT_OF_HOST_MEMORY;
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
        p->prefetched = sem;
        p->prefetch_fence = fence;
        p->stale |= r == VK_SUBOPTIMAL_KHR;
        return true;
    }
    if (sem)
        c->fn.vkDestroySemaphore(c->device, sem, nullptr);
    c->fn.vkDestroyFence(c->device, fence, nullptr);
    p->stale |= r == VK_ERROR_OUT_OF_DATE_KHR;
    if (r != VK_NOT_READY && r != VK_TIMEOUT && r != VK_ERROR_OUT_OF_DATE_KHR &&
        r != VK_ERROR_OUT_OF_HOST_MEMORY && r != VK_ERROR_OUT_OF_DEVICE_MEMORY)
        early_acquire_failed(c, c->wsi->early_acquire, r, "FIFO prefetch");
    return false;
}

static inline void wsi_show_next(WsiShowSample *sample, uint32_t next)
{
    if (!sample)
        return;
    uint64_t now = mime_now_ns();
    sample->ticks[sample->stage] += now - sample->last;
    sample->last = now;
    sample->stage = next;
    if (!sample->first[next])
        sample->first[next] = now;
}

static uint64_t wsi_profile_extra(const Swapchain *s, const Presenter *p, bool reshow)
{
    return (uint64_t)(uint8_t)s->mode | (uint64_t)(uint8_t)(p ? p->actual_mode : 255) << 8 |
           (uint64_t)s->count << 16 | (uint64_t)(p ? p->count : 0) << 24 | (uint64_t)reshow << 32;
}

/* under w->lock: timestamps describe the queue, not driver service. */
static void wsi_profile_enqueue(MvkConnection *c, MvkWsi *w, PresentJob *job)
{
    if (!c->profile)
        return;
    /* Reshow snapshots were taken under p->lock, before the swapchain could
     * disappear. Normal jobs are protected here by the connection's ordering. */
    if (!job->reshow_presenter) {
        job->profile_swapchain_serial = job->s->serial;
        job->profile_extra = wsi_profile_extra(job->s, nullptr, false);
    }
    job->profile_id = MhpNextId(c->profile);
    job->enqueued_ns = mime_now_ns();
    job->profile_depth = ++w->profile_depth;
    if (w->profile_depth > w->profile_peak_depth) {
        MhpCount(c->profile, "wsi_job_depth_peak", w->profile_depth - w->profile_peak_depth);
        w->profile_peak_depth = w->profile_depth;
    }
    if (!job->reshow_presenter)
        job->s->profile_job_id[job->index] = job->profile_id;
    MhpCount(c->profile, job->reshow_presenter ? "wsi_reshow_jobs" : "wsi_present_jobs", 1);
    MhpCount(c->profile, "wsi_job_depth_sum", job->profile_depth);
    if (!(job->profile_id % 64))
        MhpTrace(c->profile, "wsi_enqueue", job->profile_id, job->profile_swapchain_serial, job->index,
                 job->enqueued_ns, 0, job->profile_extra | (uint64_t)job->profile_depth << 40);
}

/* Only a completely covered, non-alpha SDR layer can ignore the guest's alpha.
 * The compositor's OPAQUE contract then replaces the alpha-only mask draw; RGB,
 * destination extent, scaling, image counts and synchronization stay identical.
 * Any newly exposed margin changes this decision before recording the frame. */
static bool full_opaque_frame(const Swapchain *s, const MimeUiFrame *f)
{
    const MimeRect *a = &f->area, *o = &f->opaque, *r = &f->client;
    /* Layers over the window have no opaque cut-out: record() masks their
     * whole surface. Under-window layers supply an explicit opaque rectangle. */
    bool whole = !o->left && !o->top && !o->right && !o->bottom;
    return !s->premultiplied && !s->space && !s->flip && f->shown && f->subsurface &&
           f->pixel_width && f->pixel_height && a->right > a->left && a->bottom > a->top &&
           (whole || (o->left <= a->left && o->top <= a->top && o->right >= a->right && o->bottom >= a->bottom)) &&
           r->left <= a->left && r->top <= a->top && r->right >= a->right && r->bottom >= a->bottom;
}

/* under the presenter lock: returns false if the window will show nothing. */
static bool show_ex_body(MvkConnection *c, Presenter *p, VkQueue render, uint32_t family, const Waits *waits,
                         Swapchain *s, uint32_t index, const MimeUiFrame *frame, MimeRect client, bool re_show,
                         bool fifo_handoff, uint64_t ticket, VkResult *strict, WsiShowSample *sample)
{
    MvkWsi *w = c->wsi;
    VkQueue fifo = MvkFifoQueue(c);
    bool image_wait = t_current_job && t_current_job->direct_wait;
    bool repair_acquire = strict || ticket || image_wait;
    if (!p->surface)
        return false;
    VkResult copy = MvkReleaseFailed(w->early_acquire) ? VK_ERROR_DEVICE_LOST : finish_copy(c, p, 0);
    if (copy != VK_SUCCESS) {
        if (strict)
            *strict = copy;
        return false;
    }
    if (p->hidden || !frame->shown || !frame->pixel_width || !frame->pixel_height) {
        if (has_window_images(p)) {
            VkQueue retire = fifo && p->last_queue ? p->last_queue : render;
            MvkQueueGuard guard = MvkQueueEnter(c, retire);
            c->fn.vkQueueWaitIdle(retire);
            MvkQueueLeave(&guard);
            drop_window_images(c, p);
        }
        return false;
    }
    if (p->checked_family != family) {
        VkBool32 ok = VK_FALSE;
        VkResult supported = w->SurfaceSupport(c->physical_device, family, p->surface, &ok);
        if (supported != VK_SUCCESS) {
            p->surface_lost |= supported == VK_ERROR_SURFACE_LOST_KHR;
            if (strict)
                *strict = supported;
            return false;
        }
        p->supported = ok && family_graphics(c, family);
        p->checked_family = family;
    }
    if (!p->supported || !make_frames(c, p, family)) {
        if (strict)
            *strict = p->supported ? VK_ERROR_INITIALIZATION_FAILED : VK_ERROR_FEATURE_NOT_PRESENT;
        return false;
    }
    VkExtent2D want = {frame->pixel_width, frame->pixel_height};
    bool srgb = is_srgb(s->format);
    /* one of high dynamic range shows as that where the monitor does, over the client area alone. */
    MimeMonitorColor color = {};
    bool told = s->space && display_hdr(&color);
    bool deep = told && frame->subsurface;
    /* swapchains that share the window take turns at its settings only once the one that has them stops. */
    uint64_t now = mime_now_ns();
    if (p->owner && p->owner != s->serial)
        p->opaque_shared = true;
    bool owner = !p->owner || p->owner == s->serial || now - p->owner_seen > OWNER_IDLE_NS;
    if (owner) {
        p->owner = s->serial;
        p->owner_seen = now;
    }
    /* Only the non-FIFO DX11 path uses per-image wait semaphores. */
    bool native = w->opaque_hoi4 && s->image_semaphore && frame->hoi4_native &&
                  s->extent.width == want.width && s->extent.height == want.height;
    bool opaque = (w->opaque_fastpath || native) && p->source && owner && !p->opaque_shared && full_opaque_frame(s, frame);
    bool split = fifo && fifo_handoff && p->wayland_surface && frame->subsurface && owner && !re_show &&
                 now >= p->want_last_until;
    if (fifo && p->last_queue && (p->last_queue == fifo) != split && has_window_images(p)) {
        /* A route change starts a new native generation. Do not carry mutable
         * presenter images or binary present semaphores between queues. */
        MvkQueueGuard guard = MvkQueueEnter(c, p->last_queue);
        c->fn.vkQueueWaitIdle(p->last_queue);
        MvkQueueLeave(&guard);
        drop_window_images(c, p);
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        bool rebuilt = false;
        bool settings = !p->swapchain || p->opaque_wanted != opaque ||
                        (owner && (p->srgb != srgb || p->wanted_mode != s->mode ||
                                                    p->premultiplied_wanted != s->premultiplied ||
                                                    p->deep_wanted != deep));
        if (settings || (s->compositor && s->premultiplied != p->premultiplied) || p->stale ||
            p->extent.width != want.width || p->extent.height != want.height) {
            wsi_show_next(sample, WSP_RECREATE);
            if (sample)
                sample->recreates++;
            wait_frames(c, p);
            bool mine = s->compositor || owner || !p->swapchain;
            bool encoded = mine ? srgb : p->srgb, premultiplied = mine ? s->premultiplied : p->premultiplied_wanted;
            VkPresentModeKHR mode = mine ? s->mode : p->wanted_mode;
            p->premultiplied_wanted = premultiplied;
            VkQueue retire = fifo && p->last_queue ? p->last_queue : render;
            VkResult made = make_swapchain(c, p, retire, want, encoded, mode, premultiplied,
                                            mine ? deep : p->deep_wanted, opaque, s->compositor);
            if (made != VK_SUCCESS) {
                if (strict)
                    *strict = made;
                return false;
            }
            rebuilt = true;
        }
        VkQueue queue = split && p->actual_mode == VK_PRESENT_MODE_FIFO_KHR ? fifo : render;
        if (rebuilt) {
            const char *audit = getenv("MIME_VK_WSI_AUDIT");
            if (audit && !strcmp(audit, "1"))
                mime_info("vulkan: wsi-queue conn=%u window=%u actual=%u distinct=%u family=%u render=%p native=%p",
                          c->index, p->window, (unsigned)p->actual_mode, queue != render, family,
                          (void *)render, (void *)queue);
        }
        if (strict && s->compositor && !s->premultiplied && p->masked && !mask_prepare(c, p)) {
            *strict = VK_ERROR_FEATURE_NOT_PRESENT;
            p->stale = true;
            return false;
        }
        uint32_t slots = FRAMES;
        if (w->mailbox_extra_frames && p->actual_mode == VK_PRESENT_MODE_MAILBOX_KHR &&
            p->count >= EXPERIMENT_FRAMES && !p->extra_frames_failed) {
            if (fill_frames(c, p, EXPERIMENT_FRAMES)) {
                slots = EXPERIMENT_FRAMES;
                MhpCount(c->profile, "wsi_extra_slots_frames", 1);
            } else {
                p->extra_frames_failed = true;
            }
        }
        if (p->frame >= slots)
            p->frame = 0;
        Frame *f = &p->frames[p->frame];
        if (f->abandoned_fence) {
            if (strict)
                *strict = VK_ERROR_DEVICE_LOST;
            return false;
        }
        wsi_show_next(sample, WSP_FRAME_FENCE);
        VkResult completed = c->fn.vkWaitForFences(c->device, 1, &f->fence, VK_TRUE, UINT64_MAX);
        if (f->gpu_queries)
            finish_frame_gpu(c, p, f, completed);
        if (repair_acquire && completed != VK_SUCCESS) {
            if (strict)
                *strict = completed;
            if (ticket)
                early_acquire_failed(c, w->early_acquire, completed, "native frame fence");
            report_direct_present_failure(c, completed);
            return false;
        }
        uint32_t target;
        wsi_show_next(sample, WSP_ACQUIRE);
        if (sample)
            sample->acquires++;
        VkResult r;
        if (p->prefetched) {
            target = p->prefetched_target;
            r = c->fn.vkWaitForFences(c->device, 1, &p->prefetch_fence, VK_TRUE, UINT64_MAX);
            if (r != VK_SUCCESS) {
                early_acquire_failed(c, w->early_acquire, r, "FIFO prefetch fence");
                return false;
            }
            c->fn.vkDestroyFence(c->device, p->prefetch_fence, nullptr);
            p->prefetch_fence = VK_NULL_HANDLE;
            c->fn.vkDestroySemaphore(c->device, f->acquired, nullptr);
            f->acquired = p->prefetched;
            p->prefetched = VK_NULL_HANDLE;
        } else {
            finish_fifo_present(c, p);
            r = w->AcquireNextImage(c->device, p->swapchain, ACQUIRE_TIMEOUT_NS, f->acquired, VK_NULL_HANDLE, &target);
        }
        if (sample)
            sample->acquire_result = r;
        wsi_show_next(sample, WSP_RESOURCE_PREP);
        if (strict)
            *strict = r;
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            p->stale = true;
            continue;
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
            p->surface_lost |= r == VK_ERROR_SURFACE_LOST_KHR;
            if (ticket && r == VK_ERROR_DEVICE_LOST)
                early_acquire_failed(c, w->early_acquire, r, "native acquire");
            if (r == VK_ERROR_DEVICE_LOST)
                report_direct_present_failure(c, r);
            return false;
        }
        if (r == VK_SUBOPTIMAL_KHR)
            p->stale = true;
        p->frame = (p->frame + 1) % slots;

        /* the guest surface, through the staging buffer once no frame reads it. */
        VkFormat gdi_format = p->srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
        bool upload = false;
        if (!frame->subsurface && p->shadow &&
            (p->shadow_has_dirty || !p->gdi_valid || p->gdi_format != gdi_format)) {
            if (make_gdi(c, p, p->shadow_width, p->shadow_height, gdi_format)) {
                wait_frames(c, p);
                MimeRect d = p->gdi_valid && p->shadow_has_dirty
                                 ? p->shadow_dirty
                                 : (MimeRect){0, 0, (int32_t)p->shadow_width, (int32_t)p->shadow_height};
                for (int32_t y = d.top; y < d.bottom; y++)
                    memcpy(p->staging_map + ((size_t)y * p->shadow_width + (size_t)d.left) * 4,
                           p->shadow + ((size_t)y * p->shadow_width + (size_t)d.left) * 4,
                           (size_t)(d.right - d.left) * 4);
                p->shadow_dirty = d;
                p->shadow_has_dirty = false;
                upload = true;
            }
        }
        /* the copy for captures lives only while captures ask for it. */
        bool snapshot = re_show && p->shown_snapshot;
        if (!snapshot && now < p->want_last_until)
            make_last(c, p, s->extent, srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM);
        else if (!snapshot && (p->last || p->readback)) {
            wait_frames(c, p);
            drop_last(c, p);
        }
        p->last_queue = queue;
        p->last_family = family;
        p->tone = (Tone){};
        if (s->space && convert_target(c, p, &p->convert, s->extent, p->space)) {
            p->tone = tone_of(s, told);
        } else if (p->convert.image) {
            wait_frames(c, p);
            convert_drop(c, &p->convert);
        }
        if (p->tone.on && p->space && p->last) {
            if (!convert_target(c, p, &p->standard, s->extent, SPACE_SDR)) {
                wait_frames(c, p);
                drop_last(c, p);
            }
        } else if (p->standard.image) {
            wait_frames(c, p);
            convert_drop(c, &p->standard);
        }
        if (p->tone.on)
            show_metadata(c, p, s, &color);
        bool gamma = gamma_prepare(c, p);
        bool mask = mask_prepare(c, p);
        uint32_t queries = 0;
        if (p->gpu_pool && !re_show && !gamma && !p->tone.on && !(p->gpu_frames++ % GPU_PROFILE_PERIOD)) {
            queries = mask ? GPU_PROFILE_QUERIES : 2;
            MhpCount(c->profile, "wsi_gpu_same_format_extent", s->format == p->format &&
                     s->extent.width == p->extent.width && s->extent.height == p->extent.height);
        }
        wsi_show_next(sample, WSP_RECORD);
        VkResult recorded = record(c, p, f, target, s, index, frame, upload, gamma, mask, queries, snapshot);
        if (recorded != VK_SUCCESS) {
            /* The native image and its acquire semaphore have to retire together. */
            if (strict)
                *strict = recorded;
            if (ticket)
                early_acquire_failed(c, w->early_acquire, recorded, "native frame record");
            report_direct_present_failure(c, recorded);
            p->stale = true;
            f->abandoned_fence = true;
            return false;
        }
        wsi_show_next(sample, WSP_SUBMIT_SETUP);

        Waits all = *waits;
        all.semaphores[all.count] = f->acquired;
        all.values[all.count] = 0;
        all.stages[all.count++] = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSemaphore signals[2] = {p->done[target], s->released[index]};
        uint64_t signal_values[2] = {0, 0};
        uint32_t sig_count = re_show ? 1u : 2u;
        VkTimelineSemaphoreSubmitInfo values = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, all.count,
                                                all.values, sig_count, signal_values};
        VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, c->timelines ? &values : nullptr, all.count, all.semaphores,
                               all.stages, 1, &f->cmd, sig_count, signals};
        VkResult reset = c->fn.vkResetFences(c->device, 1, &f->fence);
        if (repair_acquire && reset != VK_SUCCESS) {
            f->abandoned_fence = true;
            if (strict)
                *strict = reset;
            if (ticket)
                early_acquire_failed(c, w->early_acquire, reset, "native frame fence reset");
            report_direct_present_failure(c, reset);
            return false;
        }
        wsi_show_next(sample, WSP_QUEUE_LOCK);
        MvkQueueGuard guard = MvkQueueEnter(c, queue);
        wsi_show_next(sample, WSP_SUBMIT);
        if (sample) {
            sample->queue = queue;
            sample->queue_mutex = guard.mutex;
        }
        if (queries)
            f->gpu_submit_ns = mime_now_ns();
        VkResult submitted = c->fn.vkQueueSubmit(queue, 1, &submit, f->fence);
        if (sample) {
            sample->submits++;
            sample->submit_result = submitted;
        }
        if (submitted != VK_SUCCESS) {
            /* A recoverable failure still leaves a native image acquired. The
             * experimental path consumes its acquire semaphore and retires the
             * native generation rather than reusing that semaphore unsafely. */
            VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkSubmitInfo none = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
            if (strict)
                *strict = submitted;
            report_direct_present_failure(c, submitted);
            if (repair_acquire) {
                none.waitSemaphoreCount = 1;
                none.pWaitSemaphores = &f->acquired;
                none.pWaitDstStageMask = &stage;
                p->stale = true;
                p->last_valid = false;
                clear_shown(p);
            }
            VkResult repair = repair_acquire && submitted == VK_ERROR_DEVICE_LOST ? submitted :
                                 c->fn.vkQueueSubmit(queue, 1, &none, f->fence);
            MvkQueueLeave(&guard);
            if (repair != VK_SUCCESS) {
                f->abandoned_fence = true;
                if (ticket)
                    early_acquire_failed(c, w->early_acquire, repair, "native submit/fence repair");
            }
            wsi_show_next(sample, WSP_FINISH);
            return false;
        }
        f->gpu_queries = queries;
        if (!s->compositor && !image_wait)
            remember_frame(p, s, index, client, queue, re_show);
        /* The per-image wait path only records a frame once native Present
         * accepts it. Reserve its capture reference before accepting release. */
        bool capture_reservation = s->guest_rendered && image_wait && !re_show;
        if (capture_reservation)
            __atomic_add_fetch(&s->shown_refs[index], 1, __ATOMIC_RELEASE);
        wsi_show_next(sample, WSP_PRESENT_SETUP);
        uint64_t accepted = t_d11_key && ticket ? mime_now_ns() : 0;
        if (!re_show)
            accept_release(c, s, index, ticket);
        VkQueue present = queue;
        if (split && ticket && queue == fifo && c->queue_sync->present_queue) {
            MvkQueueLeave(&guard);
            if (t_d11_key)
                mime_info("vulkan: fifo-c-copy conn=%u key=%016llx accepted=%llu queue=%p mutex=%p",
                          c->index, (unsigned long long)t_d11_key, (unsigned long long)accepted,
                          (void *)queue, (void *)MvkQueueMutex(c, queue));
            finish_fifo_present(c, p);
            if (MvkReleaseFailed(w->early_acquire)) {
                t_current_job->display_failed = true;
                return true; /* release already accepted */
            }
            present = c->queue_sync->present_queue;
            p->retirement_present_queue = present;
            if (t_overlap_job && !p->stale && p->count > p->min_images && prefetch_fifo(c, p)) {
                FifoPresent *op = &t_overlap_job->native;
                *op = (FifoPresent){.conn=c, .queue=present, .chain=p->swapchain, .done=p->done[target],
                                    .target=target, .window=p->window, .source=p->source, .serial=frame->serial,
                                    .key=t_d11_key, .opaque=full_opaque_frame(s, frame)};
                if (dispatch_fifo(p, op)) {
                    p->active_present = op;
                    t_overlap_job->deferred = p;
                    p->needs_reshow = false;
                    return true;
                }
            }
            if (MvkReleaseFailed(w->early_acquire)) {
                t_current_job->display_failed = true;
                return true;
            }
            guard = MvkQueueEnter(c, present);
        }
        bool split_fifo_present = present != queue;
        /* Keep MAILBOX on its copy queue so the next native acquire can recycle
         * images without waiting for presentation to catch up on a second queue. */
        if (!split_fifo_present && !strict && p->actual_mode != VK_PRESENT_MODE_MAILBOX_KHR &&
            __atomic_load_n(&s->d3d12, __ATOMIC_RELAXED) && c->queue_sync && c->queue_sync->d12_present_queue &&
            c->queue_count && c->queues[0].family == family) {
            MvkQueueLeave(&guard);
            present = c->queue_sync->d12_present_queue;
            p->retirement_present_queue = present;
            guard = MvkQueueEnter(c, present);
        }
        p->retirement_present_queue = present;
        VkPresentInfoKHR info = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &p->done[target], 1, &p->swapchain,
                                 &target, nullptr};
        wsi_show_next(sample, WSP_SWAPCHAIN_LOCK);
        pthread_rwlock_rdlock(&g_swapchain_lock);
        wsi_show_next(sample, WSP_PRESENT);
        r = w->QueuePresent(present, &info);
        if (strict)
            *strict = r;
        if (sample) {
            sample->presents++;
            sample->present_result = r;
        }
        wsi_show_next(sample, WSP_FINISH);
        pthread_rwlock_unlock(&g_swapchain_lock);
        MvkQueueLeave(&guard);
        if (split_fifo_present && r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
            t_current_job->display_failed = true;
            p->stale = true;
            if (r != VK_ERROR_OUT_OF_DATE_KHR)
                early_acquire_failed(c, w->early_acquire, r, "FIFO synchronous present");
        } else if (ticket && r == VK_ERROR_DEVICE_LOST)
            early_acquire_failed(c, w->early_acquire, r, "native present");
        if (r == VK_ERROR_DEVICE_LOST || r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY)
            report_direct_present_failure(c, r);
        if (image_wait && r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            t_current_job->display_failed = true;
        p->surface_lost |= r == VK_ERROR_SURFACE_LOST_KHR;
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR || (s->compositor && r != VK_SUCCESS))
            p->stale = true;
        if (s->compositor || image_wait) {
            if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
                remember_frame(p, s, index, client, queue, re_show);
            else {
                /* The capture image can contain the rejected copy. */
                p->last_valid = false;
                clear_shown(p);
                pthread_mutex_lock(&p->info_lock);
                p->info_valid = false;
                pthread_mutex_unlock(&p->info_lock);
            }
        }
        if (capture_reservation)
            __atomic_sub_fetch(&s->shown_refs[index], 1, __ATOMIC_RELEASE);
        p->needs_reshow = false;
        return true;
    }
    return false;
}

static bool show_ex(MvkConnection *c, Presenter *p, VkQueue queue, uint32_t family, const Waits *waits, Swapchain *s,
                    uint32_t index, const MimeUiFrame *frame, MimeRect client, bool re_show, bool fifo_handoff,
                    uint64_t ticket, VkResult *strict)
{
    if (!c->profile)
        return show_ex_body(c, p, queue, family, waits, s, index, frame, client, re_show, fifo_handoff, ticket, strict, nullptr);
    WsiShowSample sample = {};
    sample.begin = sample.last = mime_now_ns();
    sample.first[WSP_SETUP] = sample.begin;
    bool shown = show_ex_body(c, p, queue, family, waits, s, index, frame, client, re_show, fifo_handoff, ticket, strict, &sample);
    uint64_t end = mime_now_ns();
    sample.ticks[sample.stage] += end - sample.last;
    sample.ticks[WSP_TOTAL] = end - sample.begin;
    for (uint32_t i = 0; i < WSP_COUNT; i++)
        MhpAdd(c->profile, wsi_show_names[i], sample.ticks[i]);
    MhpCount(c->profile, re_show ? "wsi_show_reshow_calls" : "wsi_show_normal_calls", 1);
    MhpCount(c->profile, "wsi_show_success", shown);
    MhpCount(c->profile, "wsi_show_acquire_calls", sample.acquires);
    MhpCount(c->profile, "wsi_show_recreate_calls", sample.recreates);
    MhpCount(c->profile, "wsi_show_submit_calls", sample.submits);
    MhpCount(c->profile, "wsi_show_present_calls", sample.presents);
    MhpCount(c->profile, "wsi_requested_fifo", s->mode == VK_PRESENT_MODE_FIFO_KHR);
    MhpCount(c->profile, "wsi_requested_immediate", s->mode == VK_PRESENT_MODE_IMMEDIATE_KHR);
    MhpCount(c->profile, "wsi_actual_fifo", p->actual_mode == VK_PRESENT_MODE_FIFO_KHR);
    MhpCount(c->profile, "wsi_actual_mailbox", p->actual_mode == VK_PRESENT_MODE_MAILBOX_KHR);
    MhpCount(c->profile, "wsi_actual_immediate", p->actual_mode == VK_PRESENT_MODE_IMMEDIATE_KHR);
    MhpCount(c->profile, "wsi_opaque_fast_frames", p->opaque_fast);
    MhpCount(c->profile, "wsi_mask_frames", p->masked);
    if (t_d11_key)
        MhpD11Record(c->profile, &(MhpD11Row){
            .key = t_d11_key, .swapchain = s->serial, .index = index, .at_ns = sample.begin,
            .total_ns = sample.ticks[WSP_TOTAL], .span = MHP_D11_NATIVE,
            .queue = (uintptr_t)sample.queue, .queue_mutex = (uintptr_t)sample.queue_mutex,
            .native = {
                .present_at_ns = sample.first[WSP_PRESENT], .submit_at_ns = sample.first[WSP_SUBMIT],
                .fence_ns = sample.ticks[WSP_FRAME_FENCE], .acquire_ns = sample.ticks[WSP_ACQUIRE],
                .record_ns = sample.ticks[WSP_RECORD], .queue_lock_ns = sample.ticks[WSP_QUEUE_LOCK],
                .submit_ns = sample.ticks[WSP_SUBMIT], .swapchain_lock_ns = sample.ticks[WSP_SWAPCHAIN_LOCK],
                .present_ns = sample.ticks[WSP_PRESENT], .requested = s->mode, .actual = p->actual_mode,
                .acquires = sample.acquires, .submits = sample.submits, .presents = sample.presents,
                .acquire_result = sample.acquire_result, .present_result = sample.present_result,
            },
        });
    uint64_t id = t_profile_job ? t_profile_job : MhpNextId(c->profile);
    if (!(id % 64)) {
        uint64_t extra = wsi_profile_extra(s, p, re_show);
        MhpTrace(c->profile, "wsi_show", id, s->serial, index, sample.begin, sample.ticks[WSP_TOTAL], extra);
        static const uint32_t trace_stages[] = {WSP_FRAME_FENCE, WSP_ACQUIRE, WSP_RECORD, WSP_QUEUE_LOCK,
                                                WSP_SUBMIT, WSP_SWAPCHAIN_LOCK, WSP_PRESENT};
        for (uint32_t k = 0; k < MIME_ARRAY_COUNT(trace_stages); k++) {
            uint32_t stage = trace_stages[k];
            if (sample.first[stage])
                MhpTrace(c->profile, wsi_show_names[stage], id, s->serial, index,
                         sample.first[stage], sample.ticks[stage], extra);
        }
        MhpTrace(c->profile, "wsi_driver_acquire_result", id, s->serial,
                 (uint64_t)(int64_t)sample.acquire_result, sample.first[WSP_ACQUIRE], 0, extra);
        MhpTrace(c->profile, "wsi_driver_present_result", id, s->serial,
                 (uint64_t)(int64_t)sample.present_result, sample.first[WSP_PRESENT], 0, extra);
    }
    return shown;
}

/* the part of the client area that shows, empty when none does. */
static MimeRect shown_area(const MvkTarget *t)
{
    MimeRect r = {MIME_MAX(t->visible.left, t->client.left), MIME_MAX(t->visible.top, t->client.top),
                  MIME_MIN(t->visible.right, t->client.right), MIME_MIN(t->visible.bottom, t->client.bottom)};
    if (r.right <= r.left || r.bottom <= r.top)
        return (MimeRect){};
    return r;
}

/* A placement notice increments stamp even when its geometry is unchanged.
 * Compare the complete placement, not the notice sequence number. Native
 * generation is checked separately by the ready floor and presenter state. */
static bool same_placement(const MvkTarget *a, const MvkTarget *b)
{
    return a->window == b->window && a->source == b->source && a->order == b->order &&
           !memcmp(&a->client, &b->client, sizeof(a->client)) &&
           !memcmp(&a->visible, &b->visible, sizeof(a->visible));
}

/* Called with p->lock. Only the presenter consumes jobs; destruction drains it.
 * Lock order is p->lock -> w->lock -> queue guard. No w->lock holder takes p->lock.
 * Keep w->lock through the release submission, so a new queue cannot signal the
 * shared timeline between our provenance check and completion observation. */
static bool mailbox_release_old(MvkConnection *c, Presenter *p, const PresentJob *job,
                                const Waits *waits, const MimeUiFrame *frame)
{
    MvkWsi *w = c->wsi;
    if (!w->mailbox_coalesce || !job)
        return false;
    MhpCount(c->profile, "wsi_mailbox_checks", 1);
    if (!p->swapchain || !p->surface || !p->attached || p->hidden || p->stale ||
        p->needs_reshow || p->reshow_queued || !frame->shown || !frame->subsurface ||
        frame->pixel_width != p->extent.width || frame->pixel_height != p->extent.height ||
        p->actual_mode != VK_PRESENT_MODE_MAILBOX_KHR || p->wanted_mode != job->s->mode ||
        (job->s->mode != VK_PRESENT_MODE_IMMEDIATE_KHR && job->s->mode != VK_PRESENT_MODE_MAILBOX_KHR) ||
        p->owner != job->s->serial ||
        p->shown_from != job->s || p->last_queue != job->queue || p->last_family != job->family ||
        job->ready <= p->mailbox_ready_floor || p->space || job->s->space ||
        p->srgb != is_srgb(job->s->format) || p->premultiplied_wanted != job->s->premultiplied ||
        p->want_last_until > mime_now_ns() || p->pending_copy ||
        !same_placement(&p->last_target, &job->target)) {
        MhpCount(c->profile, "wsi_mailbox_state_fallback", 1);
        if (c->profile) {
            MhpCount(c->profile, "wsi_mailbox_no_surface", !p->swapchain || !p->surface || !p->attached);
            MhpCount(c->profile, "wsi_mailbox_hidden_stale", p->hidden || p->stale || p->needs_reshow || p->reshow_queued);
            MhpCount(c->profile, "wsi_mailbox_frame_extent", !frame->shown || !frame->subsurface ||
                     frame->pixel_width != p->extent.width || frame->pixel_height != p->extent.height);
            MhpCount(c->profile, "wsi_mailbox_mode", p->actual_mode != VK_PRESENT_MODE_MAILBOX_KHR ||
                     p->wanted_mode != job->s->mode);
            MhpCount(c->profile, "wsi_mailbox_generation", job->ready <= p->mailbox_ready_floor);
            MhpCount(c->profile, "wsi_mailbox_owner", p->owner != job->s->serial || p->shown_from != job->s);
            MhpCount(c->profile, "wsi_mailbox_last_queue", p->last_queue != job->queue || p->last_family != job->family);
            MhpCount(c->profile, "wsi_mailbox_target", !same_placement(&p->last_target, &job->target));
            MhpCount(c->profile, "wsi_mailbox_capture", p->want_last_until > mime_now_ns() || p->pending_copy);
        }
        return false;
    }
    bool released = false;
    pthread_mutex_lock(&w->lock);
    const PresentJob *next = w->first;
    if (w->stop || w->mailbox_blocked || w->mailbox_queue != job->queue ||
        !next || next->reshow_presenter || next->s != job->s || next->queue != job->queue ||
        next->family != job->family || next->index == job->index || next->ready <= job->ready ||
        !same_placement(&next->target, &job->target)) {
        MhpCount(c->profile, "wsi_mailbox_job_fallback", 1);
    } else {
        /* All ready signals since creation were submitted successfully, in order,
         * on this one queue, after consuming the guest's binary waits. A later
         * counter value therefore also proves this particular successor ready.
         * Never infer readiness merely from the presence of a successor. */
        uint64_t completed = 0;
        VkResult r = c->fn.vkGetSemaphoreCounterValue(c->device, w->ready, &completed);
        if (r == VK_SUCCESS && completed >= next->ready) {
            released = release_only(c, job->queue, waits, job->s, job->index, 0);
            if (!released) {
                w->mailbox_blocked = true;
                MhpCount(c->profile, "wsi_mailbox_release_failed", 1);
            } else {
                MhpCount(c->profile, "wsi_mailbox_skipped", 1);
            }
        } else {
            MhpCount(c->profile, "wsi_mailbox_not_ready", 1);
            if (r != VK_SUCCESS)
                w->mailbox_blocked = true;
        }
    }
    pthread_mutex_unlock(&w->lock);
    return released;
}

/* keeps the last presented image for captures when the host window is hidden or has no surface. */
static bool keep_hidden(MvkConnection *c, Presenter *p, VkQueue queue, uint32_t family, const Waits *waits,
                        Swapchain *s, uint32_t index, MimeRect client, bool *retained_out)
{
    *retained_out = false;
    if (!s->extent.width || !s->extent.height || !family_graphics(c, family) || !make_frames(c, p, family))
        return false;
    uint64_t now = mime_now_ns();
    bool srgb = is_srgb(s->format);
    bool submitted = false;
    if (now < p->want_last_until) {
        if (make_last(c, p, s->extent, srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM)) {
            p->tone = (Tone){};
            MimeMonitorColor ignored;
            if (s->space && convert_target(c, p, &p->convert, s->extent, SPACE_SDR))
                p->tone = tone_of(s, display_hdr(&ignored));
            else if (p->convert.image) {
                wait_frames(c, p);
                convert_drop(c, &p->convert);
            }
            Frame *f = &p->frames[p->frame];
            c->fn.vkWaitForFences(c->device, 1, &f->fence, VK_TRUE, UINT64_MAX);
            p->frame = (p->frame + 1) % FRAMES;
            VkCommandBuffer cmd = f->cmd;
            VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                              VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            c->fn.vkBeginCommandBuffer(cmd, &begin);
            VkImage src = s->images[index], kept = src;
            bool flip = s->flip;
            if (p->tone.on) {
                barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                        VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                convert_draw(c, cmd, s, index, &p->convert, p->tone);
                kept = p->convert.image;
                flip = false;
            } else {
                barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0,
                        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT);
            }
            barrier(c, cmd, p->last, p->last_valid ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            blit(c, cmd, kept, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 (Box){0, 0, s->extent.width, s->extent.height}, s->extent.width, s->extent.height,
                 p->last, (Box){0, 0, p->last_extent.width, p->last_extent.height}, p->last_extent.width,
                 p->last_extent.height, flip);
            barrier(c, cmd, p->last, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
            release_source(c, cmd, src, p->tone.on);
            c->fn.vkEndCommandBuffer(cmd);
            uint64_t none = 0;
            VkTimelineSemaphoreSubmitInfo values = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr,
                                                    waits->count, waits->values, 1, &none};
            VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                   c->timelines ? &values : nullptr,
                                   waits->count,
                                   waits->semaphores,
                                   waits->stages,
                                   1,
                                   &cmd,
                                   1,
                                   &s->released[index]};
            c->fn.vkResetFences(c->device, 1, &f->fence);
            if (submit_locked(c, queue, &submit, f->fence) == VK_SUCCESS) {
                s->pending[index] = true;
                p->last_valid = true;
                submitted = true;
            } else {
                VkSubmitInfo empty = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submit_locked(c, queue, &empty, f->fence);
                p->last_valid = false;
            }
        } else {
            p->last_valid = false;
        }
    } else if (p->last || p->readback) {
        wait_frames(c, p);
        drop_last(c, p);
    }
    clear_shown(p);
    p->last_queue = queue;
    p->last_family = family;
    p->shown_from = s;
    p->shown_index = index;
    if (s->guest_rendered)
        __atomic_add_fetch(&s->shown_refs[index], 1, __ATOMIC_RELEASE);
    p->shown_extent = s->extent;
    p->premultiplied_wanted = s->premultiplied;
    p->last_client = client;
    p->last_serial++;
    pthread_mutex_lock(&p->info_lock);
    p->info_valid = true;
    p->info_width = s->extent.width;
    p->info_height = s->extent.height;
    p->info_client = client;
    p->info_serial = p->last_serial;
    pthread_mutex_unlock(&p->info_lock);
    /* Publishing the source for reshow does not require a GPU copy for capture. */
    *retained_out = true;
    return submitted;
}

/* presents one swapchain, or just releases its image when the window is hidden. */
static void present_one(MvkConnection *c, VkQueue queue, uint32_t family, const Waits *waits, Swapchain *s,
                        uint32_t index, const MvkTarget *t, const PresentJob *job, VkResult *strict)
{
    MvkWsi *w = c->wsi;
    /* a window of the guest keeps a presenter for each window that presents where the display has layers, else one. */
    uint32_t source = mime_ui_vk_layers() ? t->source : 0;
    if (s->presenter && (s->presenter->window != t->window || s->presenter->source != source)) {
        presenter_put(c, s->presenter);
        s->presenter = nullptr;
    }
    if (!s->presenter && t->window && can_present(w))
        s->presenter = presenter_get(c, t->window, source);
    Presenter *p = s->presenter;
    bool shown = false;
    /*
     * a frame comes with the place its window had when the guest made it, and the window may have moved since: the
     * guest told that in a layer notice, and the old place would put the layer back over what was painted there.
     */
    MvkTarget now = *t;
    int32_t width = t->client.right - t->client.left, height = t->client.bottom - t->client.top;
    if (p) {
        pthread_mutex_lock(&g_presenters_lock);
        if (now.stamp && p->placed.stamp && (int32_t)(p->placed.stamp - now.stamp) > 0) {
            now.client = p->placed.client;
            now.visible = p->placed.visible;
            now.order = p->placed.order;
            now.stamp = p->placed.stamp;
        }
        pthread_mutex_unlock(&g_presenters_lock);
        t = &now;
    }
    MimeRect area = shown_area(t);
    if (p) {
        if (area.right > area.left || p->surface) {
            VkResult attached = presenter_attach(c, p, area, t->order);
            if (strict && attached != VK_SUCCESS)
                *strict = attached;
        }
        MimeUiFrame frame = {};
        /* the image keeps the size its frame was made for, where the client area is now. */
        MimeUiPlace place = {t->client, t->visible, t->order, t->stamp, false};
        MimeRect image = {t->client.left, t->client.top, t->client.left + width, t->client.top + height};
        if (mime_ui_vk_frame(t->window, source, &place, image, &frame)) {
            bool surface_lost = false;
            if (!frame.subsurface)
                refresh_shadow(p, &frame);
            pthread_mutex_lock(&p->lock);
            if (job && same_placement(t, &job->target) && mailbox_release_old(c, p, job, waits, &frame)) {
                pthread_mutex_unlock(&p->lock);
                /* A released source is not a displayed frame. Keep the last
                 * actually submitted image/target for reshow and readback. */
                mime_ui_vk_shown(t->window, source, frame.serial, false, false);
                return;
            }
            shown = show_ex(c, p, queue, family, waits, s, index, &frame, t->client, false,
                            job && job->fifo_handoff, job ? job->release_ticket : 0, strict);
            if (!strict || *strict == VK_SUCCESS || *strict == VK_SUBOPTIMAL_KHR) {
                p->last_source = t->source;
                p->last_target = *t;
            }
            if (p->surface && (p->surface_lost || (strict && *strict == VK_ERROR_SURFACE_LOST_KHR))) {
                MvkQueueGuard guard = MvkQueueEnter(c, p->last_queue ? p->last_queue : queue);
                c->fn.vkQueueWaitIdle(p->last_queue ? p->last_queue : queue);
                MvkQueueLeave(&guard);
                drop_surface(c, p);
                surface_lost = true;
            }
            pthread_mutex_unlock(&p->lock);
            if (frame.subsurface && !(job && job->deferred))
                mime_ui_vk_shown(t->window, source, frame.serial, shown && !surface_lost && !(job && job->display_failed) &&
                                (!strict || *strict == VK_SUCCESS || *strict == VK_SUBOPTIMAL_KHR),
                                full_opaque_frame(s, &frame));
        }
    }
    if (job && job->deferred) {
        pthread_mutex_lock(&g_presenters_lock);
        p->refs++;
        pthread_mutex_unlock(&g_presenters_lock);
    }
    if (!shown && !MvkReleaseFailed(w->early_acquire)) {
        bool submitted = false, retained = false;
        if (p) {
            pthread_mutex_lock(&p->lock);
            p->last_source = t->source;
            p->last_target = *t;
            submitted = keep_hidden(c, p, queue, family, waits, s, index, t->client, &retained);
            if (retained)
                p->needs_reshow = true;
            pthread_mutex_unlock(&p->lock);
        }
        if (submitted) {
            /* The hidden copy owns the released image. Accept a matching ticket exactly once after
             * the retained state is published, before the reshow notification. */
            if (job && job->release_ticket)
                accept_release(c, s, index, job->release_ticket);
        } else if (!release_only(c, queue, waits, s, index, job ? job->release_ticket : 0)) {
            if (strict)
                *strict = VK_ERROR_DEVICE_LOST;
            report_direct_present_failure(c, VK_ERROR_DEVICE_LOST);
            return;
        }
        /* A configure can complete while keep_hidden publishes the frame. Recheck after unlocking
         * and submitting the guest waits, even when no capture copy was needed. */
        if (retained)
            mime_ui_vk_reshow_if_ready(t->window);
    }
}

static bool start_presenting(MvkConnection *c, MvkWsi *w);

static void presenter_try_reshow(Presenter *p)
{
    pthread_mutex_lock(&g_presenters_lock);
    MvkTarget placed = p->placed;
    pthread_mutex_lock(&p->lock);
    if (p->hidden || !p->needs_reshow || p->reshow_queued || !p->shown_from || !p->last_queue) {
        pthread_mutex_unlock(&p->lock);
        pthread_mutex_unlock(&g_presenters_lock);
        return;
    }
    MvkTarget t = p->last_target;
    if (placed.stamp && (!t.stamp || (int32_t)(placed.stamp - t.stamp) >= 0)) {
        t.client = placed.client;
        t.visible = placed.visible;
        t.order = placed.order;
        t.stamp = placed.stamp;
    }
    MimeRect area = shown_area(&t);
    MvkConnection *c = p->conn;
    MvkWsi *w = c->wsi;
    if (area.right <= area.left || !w || !start_presenting(c, w)) {
        pthread_mutex_unlock(&p->lock);
        pthread_mutex_unlock(&g_presenters_lock);
        return;
    }
    PresentJob *job = calloc(1, sizeof(*job));
    if (!job) {
        pthread_mutex_unlock(&p->lock);
        pthread_mutex_unlock(&g_presenters_lock);
        return;
    }
    p->stale = true;
    p->reshow_queued = true;
    p->refs++;
    *job = (PresentJob){.s = p->shown_from,
                        .index = p->shown_index,
                        .target = t,
                        /* No fresh ready wait: reread on the guest's queue. */
                        .queue = p->last_queue == MvkFifoQueue(c) ? c->queues[0].queue : p->last_queue,
                        .family = p->last_family,
                        .reshow_presenter = p,
                        .reshow_serial = p->last_serial,
                        .profile_swapchain_serial = c->profile ? p->shown_from->serial : 0,
                        .profile_extra = c->profile ? wsi_profile_extra(p->shown_from, p, true) : 0};
    pthread_mutex_unlock(&p->lock);
    pthread_mutex_unlock(&g_presenters_lock);

    pthread_mutex_lock(&w->lock);
    if (w->stop || job->s->reshow_closed) {
        pthread_mutex_unlock(&w->lock);
        pthread_mutex_lock(&p->lock);
        p->reshow_queued = false;
        pthread_mutex_unlock(&p->lock);
        presenter_put(c, p);
        free(job);
        return;
    }
    wsi_profile_enqueue(c, w, job);
    if (w->last)
        w->last->next = job;
    else
        w->first = job;
    w->last = job;
    pthread_cond_broadcast(&w->cond);
    pthread_mutex_unlock(&w->lock);
}

static void present_reshow(MvkConnection *c, PresentJob *job)
{
    Presenter *p = job->reshow_presenter;
    pthread_mutex_lock(&g_presenters_lock);
    MvkTarget placed = p->placed;
    pthread_mutex_lock(&p->lock);
    p->reshow_queued = false;
    if (MvkReleaseFailed(c->wsi->early_acquire) || p->hidden || !p->needs_reshow || !p->shown_from ||
        p->last_serial != job->reshow_serial) {
        pthread_mutex_unlock(&p->lock);
        pthread_mutex_unlock(&g_presenters_lock);
        presenter_put(c, p);
        return;
    }
    MvkTarget t = job->target;
    if (placed.stamp && (!t.stamp || (int32_t)(placed.stamp - t.stamp) >= 0)) {
        t.client = placed.client;
        t.visible = placed.visible;
        t.order = placed.order;
        t.stamp = placed.stamp;
    }
    Swapchain *s = p->shown_from;
    uint32_t index = p->shown_index;
    uint32_t source = p->source;
    MimeRect last_client = p->last_client;
    pthread_mutex_unlock(&p->lock);
    pthread_mutex_unlock(&g_presenters_lock);

    MimeRect area = shown_area(&t);
    if (area.right <= area.left) {
        presenter_put(c, p);
        return;
    }
    presenter_attach(c, p, area, t.order);
    MimeUiFrame frame = {};
    MimeUiPlace place = {t.client, t.visible, t.order, t.stamp, false};
    int32_t width = last_client.right - last_client.left, height = last_client.bottom - last_client.top;
    if (width <= 0 || height <= 0) {
        width = t.client.right - t.client.left;
        height = t.client.bottom - t.client.top;
    }
    MimeRect image = {t.client.left, t.client.top, t.client.left + width, t.client.top + height};
    bool opaque = false;
    if (mime_ui_vk_frame(t.window, source, &place, image, &frame)) {
        if (!frame.subsurface)
            refresh_shadow(p, &frame);
        bool shown = false;
        pthread_mutex_lock(&p->lock);
        if (!p->hidden && p->needs_reshow && p->shown_from == s && p->shown_index == index &&
            p->last_serial == job->reshow_serial) {
            Waits waits = {};
            if (p->shown_snapshot && p->last_copy_queue != job->queue)
                wait_frames(c, p);
            p->last_target = t;
            VkResult result = VK_NOT_READY;
            shown = show_ex(c, p, job->queue, job->family, &waits, s, index, &frame, image, true, false, 0,
                            s->compositor ? &result : nullptr);
            if (s->compositor)
                shown = shown && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR);
            opaque = full_opaque_frame(s, &frame);
        }
        pthread_mutex_unlock(&p->lock);
        if (frame.subsurface)
            mime_ui_vk_shown(t.window, source, frame.serial, shown, opaque);
    }
    presenter_put(c, p);
}

static void *presenting_main(void *arg)
{
    MvkConnection *c = arg;
    MvkWsi *w = c->wsi;
    PresentJob *deferred = nullptr;
    mime_set_thread_name("mime-vk-present");
    pthread_mutex_lock(&w->lock);
    for (;;) {
        while (!w->first && !w->stop)
            pthread_cond_wait(&w->cond, &w->lock);
        if (!w->first)
            break;
        PresentJob *job = w->first;
        w->first = job->next;
        if (!w->first)
            w->last = nullptr;
        w->busy = true;
        uint64_t dequeued = c->profile ? mime_now_ns() : 0;
        if (c->profile && w->profile_depth)
            w->profile_depth--;
        PresentJob *next = w->first;
        t_current_job = job;
        t_overlap_job = !deferred && job->fifo_handoff && job->release_ticket && next && next->release_ticket &&
                        next->s == job->s && next->queue == job->queue &&
                        same_placement(&next->target, &job->target) ? job : nullptr;
        pthread_mutex_unlock(&w->lock);
        if (c->profile) {
            MhpAdd(c->profile, "wsi_job_queue_age", dequeued - job->enqueued_ns);
            if (!(job->profile_id % 64))
                MhpTrace(c->profile, "wsi_dequeue", job->profile_id, job->profile_swapchain_serial, job->index,
                         dequeued, dequeued - job->enqueued_ns, job->profile_extra);
        }
        t_profile_job = job->profile_id;
        t_d11_key = job->d11_key;
        uint64_t service_begin = c->profile ? mime_now_ns() : 0;
        if (job->reshow_presenter) {
            present_reshow(c, job);
            uint64_t service_end = c->profile ? mime_now_ns() : 0;
            if (c->profile) {
                MhpAdd(c->profile, "wsi_reshow_service", service_end - service_begin);
                if (!(job->profile_id % 64))
                    MhpTrace(c->profile, "wsi_reshow_service", job->profile_id, job->profile_swapchain_serial, job->index,
                             service_begin, service_end - service_begin, job->profile_extra);
            }
            t_profile_job = t_d11_key = 0;
            pthread_mutex_lock(&w->lock);
            w->busy = false;
            pthread_cond_broadcast(&w->cond);
            free(job);
            continue;
        }
        Waits waits = {};
        if (job->ready || job->direct_wait) {
            waits.semaphores[0] = job->direct_wait ? job->direct_wait : w->ready;
            waits.stages[0] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            waits.values[0] = job->ready;
            waits.count = 1;
        }
        if (!MvkReleaseFailed(w->early_acquire)) {
            if (job->direct_wait && job->d12_slot != MVK_D12_NO_SLOT &&
                __atomic_load_n(&c->header->d12_submit_status[job->d12_slot], __ATOMIC_ACQUIRE) != VK_SUCCESS)
                release_only(c, job->queue, &waits, job->s, job->index, job->release_ticket);
            else
                present_one(c, job->queue, job->family, &waits, job->s, job->index, &job->target, job, nullptr);
        }
        uint64_t service_end = c->profile ? mime_now_ns() : 0;
        if (c->profile) {
            MhpAdd(c->profile, "wsi_present_service", service_end - service_begin);
            if (!(job->profile_id % 64))
                MhpTrace(c->profile, "wsi_service", job->profile_id, job->profile_swapchain_serial, job->index,
                         service_begin, service_end - service_begin, job->profile_extra);
        }
        if (job->d11_key)
            MhpD11Record(c->profile, &(MhpD11Row){
                .key = job->d11_key, .swapchain = job->profile_swapchain_serial, .index = job->index,
                .at_ns = service_begin, .total_ns = service_end - service_begin, .span = MHP_D11_JOB,
                .job = {.age_ns = dequeued - job->enqueued_ns, .depth = job->profile_depth, .async = true},
            });
        t_profile_job = t_d11_key = 0;
        t_overlap_job = t_current_job = nullptr;
        if (deferred) {
            Presenter *owner = deferred->deferred;
            pthread_mutex_lock(&owner->lock);
            finish_fifo_present(c, owner);
            pthread_mutex_unlock(&owner->lock);
            FifoPresent *op = &deferred->native;
            mime_ui_vk_shown(op->window, op->source, op->serial,
                             op->result == VK_SUCCESS || op->result == VK_SUBOPTIMAL_KHR, op->opaque);
            presenter_put(c, owner);
        }
        pthread_mutex_lock(&w->lock);
        if (deferred) {
            deferred->s->queued[deferred->index]--;
            free(deferred);
            deferred = nullptr;
        }
        if (job->deferred) {
            /* Its checked successor is already queued; stop drains that successor too. */
            deferred = job;
            continue;
        }
        job->s->queued[job->index]--;
        w->busy = false;
        pthread_cond_broadcast(&w->cond);
        free(job);
    }
    pthread_mutex_unlock(&w->lock);
    return nullptr;
}

void mvk_wsi_drain(MvkConnection *c)
{
    MvkWsi *w = c->wsi;
    if (!w || !__atomic_load_n(&w->running, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&w->lock);
    while (w->first || w->busy)
        pthread_cond_wait(&w->cond, &w->lock);
    pthread_mutex_unlock(&w->lock);
}

/* A capture must not wait indefinitely for the present queue to drain. */
void mvk_wsi_drain_until(MvkConnection *c, uint64_t deadline)
{
    if (!time_left(deadline) || !lock_until(&g_capture_drain_lock, deadline))
        return;
    MvkWsi *w = __atomic_load_n(&c->wsi, __ATOMIC_ACQUIRE);
    if (w && !w->capture_drain_closed && lock_until(&w->lock, deadline)) {
        uint64_t left = time_left(deadline);
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        uint64_t ns = (uint64_t)until.tv_nsec + left;
        until.tv_sec += (time_t)(ns / 1000000000ull);
        until.tv_nsec = (long)(ns % 1000000000ull);
        while ((w->first || w->busy) && time_left(deadline) &&
               !pthread_cond_timedwait(&w->cond, &w->lock, &until))
            ;
        pthread_mutex_unlock(&w->lock);
    }
    pthread_mutex_unlock(&g_capture_drain_lock);
}

static void stop_presenting(MvkConnection *c)
{
    MvkWsi *w = c->wsi;
    if (!w)
        return;
    pthread_mutex_lock(&w->lock);
    /* A show notification cannot restart the worker during device teardown. */
    w->stop = true;
    bool running = __atomic_load_n(&w->running, __ATOMIC_ACQUIRE);
    pthread_cond_broadcast(&w->cond);
    pthread_mutex_unlock(&w->lock);
    if (!running)
        return;
    pthread_join(w->thread, nullptr);
    __atomic_store_n(&w->running, false, __ATOMIC_RELEASE);
    if (w->ready) {
        /* submissions still in flight signal it. */
        MvkDeviceGuard guard = MvkDeviceEnter(c);
        c->fn.vkDeviceWaitIdle(c->device);
        MvkDeviceLeave(&guard);
        c->fn.vkDestroySemaphore(c->device, w->ready, nullptr);
    }
    w->ready = VK_NULL_HANDLE;
}

/* the presenting thread and its ready timeline, made at the first present. */
static bool start_presenting(MvkConnection *c, MvkWsi *w)
{
    if (__atomic_load_n(&w->running, __ATOMIC_ACQUIRE))
        return true;
    if (!c->timelines)
        return false;
    pthread_mutex_lock(&w->lock);
    if (!w->stop && !__atomic_load_n(&w->running, __ATOMIC_RELAXED)) {
        VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                          VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
        if (c->fn.vkCreateSemaphore(c->device, &info, nullptr, &w->ready) == VK_SUCCESS) {
            w->ready_value = 0;
            if (!pthread_create(&w->thread, nullptr, presenting_main, c)) {
                __atomic_store_n(&w->running, true, __ATOMIC_RELEASE);
            } else {
                c->fn.vkDestroySemaphore(c->device, w->ready, nullptr);
                w->ready = VK_NULL_HANDLE;
            }
        }
    }
    bool running = !w->stop && __atomic_load_n(&w->running, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&w->lock);
    return running;
}

/* (queue id, wait count, semaphore ids, count, then (swapchain id, index, window, client rect) each) */
void mvk_wsi_present(MvkCall *call, uint32_t d12_slot)
{
    MvkConnection *c = call->conn;
    bool checked = call->header.reply != MVK_NO_REPLY;
    VkResult result = VK_ERROR_DEVICE_LOST;
    MvkDecoder *d = &call->in;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    Waits waits = {};
    uint32_t wait_count = mvk_get_u32(d);
    if (wait_count > MIME_ARRAY_COUNT(waits.semaphores) - 1) {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
        goto reply;
    }
    for (uint32_t i = 0; i < wait_count; i++) {
        VkSemaphore sem = (VkSemaphore)mvk_get_handle(d, 0);
        if (sem) {
            waits.semaphores[waits.count] = sem;
            waits.stages[waits.count++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        }
    }
    uint32_t count = mvk_get_u32(d);
    uint32_t family = 0;
    if (d->error || !queue || !queue_family(c, queue, &family) || (checked && count != 1))
        goto reply;
    MvkWsi *w = wsi_of(c);
    if (!w) {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
        goto reply;
    }
    if (checked)
        mvk_wsi_drain(c);
    bool aside = !checked && start_presenting(c, w);
    /* Direct3D owns a binary semaphore per virtual image. Acquire waits for its
     * present job to submit a release before it can schedule reuse of that
     * image, so the native copy can consume the semaphore itself. */
    bool direct = false;
    if (aside && count == 1 && wait_count == 1 && waits.count == 1) {
        MvkDecoder swapchain_fields = *d;
        Swapchain *s = (Swapchain *)(uintptr_t)mvk_get_handle(&swapchain_fields, 0);
        direct = !swapchain_fields.error && s && (d12_slot != MVK_D12_NO_SLOT || s->image_semaphore);
    }
    /*
     * consume guest semaphores once in ring order, before the guest may signal them again. process multiple
     * swapchains sequentially, or signal the next ready timeline value for the presenter thread.
     */
    uint64_t ready = 0;
    VkResult ready_result = VK_SUCCESS;
    bool ready_submitted = false;
    bool mailbox_track = aside && w->mailbox_coalesce;
    if (mailbox_track) {
        pthread_mutex_lock(&w->lock);
        if (direct || count != 1 || (w->mailbox_queue && w->mailbox_queue != queue))
            w->mailbox_blocked = true;
        if (!w->mailbox_queue)
            w->mailbox_queue = queue;
    }
    if (!direct && waits.count && (aside || count > 1)) {
        uint64_t value = aside ? ++w->ready_value : 0;
        VkTimelineSemaphoreSubmitInfo values = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, waits.count,
                                                waits.values, 1, &value};
        VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, aside ? &values : nullptr, waits.count, waits.semaphores,
                               waits.stages, 0, nullptr, aside ? 1 : 0, aside ? &w->ready : nullptr};
        ready_result = submit_locked(c, queue, &submit, VK_NULL_HANDLE);
        ready_submitted = aside && ready_result == VK_SUCCESS;
        if (mailbox_track && ready_result != VK_SUCCESS)
            w->mailbox_blocked = true;
        if (!aside && ready_result == VK_SUCCESS) {
            MvkQueueGuard guard = MvkQueueEnter(c, queue);
            ready_result = c->fn.vkQueueWaitIdle(queue);
            MvkQueueLeave(&guard);
        }
        ready = value;
        waits.count = 0;
    }
    if (mailbox_track)
        pthread_mutex_unlock(&w->lock);
    if (ready_result != VK_SUCCESS) {
        /* A rejected submit cannot signal the timeline used by the presenter. */
        if (d12_slot != MVK_D12_NO_SLOT)
            mvk_d12_submit_failed(c, d12_slot, ready_result);
        else if (!checked)
            early_acquire_failed(c, w->early_acquire, ready_result, "ready submit");
        result = ready_result;
        goto reply;
    }
    for (uint32_t i = 0; i < count; i++) {
        Swapchain *s = (Swapchain *)(uintptr_t)mvk_get_handle(d, 0);
        uint32_t index = mvk_get_u32(d);
        MvkTarget target = {.window = mvk_get_u32(d)};
        target.client.left = (int32_t)mvk_get_u32(d);
        target.client.top = (int32_t)mvk_get_u32(d);
        target.client.right = (int32_t)mvk_get_u32(d);
        target.client.bottom = (int32_t)mvk_get_u32(d);
        target.source = mvk_get_u32(d);
        target.order = mvk_get_u32(d);
        target.visible.left = (int32_t)mvk_get_u32(d);
        target.visible.top = (int32_t)mvk_get_u32(d);
        target.visible.right = (int32_t)mvk_get_u32(d);
        target.visible.bottom = (int32_t)mvk_get_u32(d);
        target.stamp = mvk_get_u32(d);
        if (d->error || !s || index >= s->count)
            break;
        /* a released image is acquired before its next present: anything else is the guest's mistake. */
        if (s->pending[index]) {
            mime_warn("vulkan: image %u of a swapchain presented twice", index);
            continue;
        }
        if (d12_slot != MVK_D12_NO_SLOT)
            __atomic_store_n(&s->d3d12, true, __ATOMIC_RELAXED);
        uint64_t d11_key = c->profile && count == 1 ? mvk_wsi_get_trace(d) : 0;
        bool fifo_job = s->d3d11_fifo && count == 1 && c->queue_count == 1 && queue == c->queues[0].queue;
        bool early_fifo = w->fifo_early_acquire && fifo_job && ready_submitted;
        if (!aside) {
            if (checked && !s->compositor) {
                const char *audit = getenv("MIME_VK_WSI_AUDIT");
                if (s->guest_rendered && audit && !strcmp(audit, "1"))
                    mime_info("vulkan: dcomp direct present conn=%u chain=%llu alpha=%u",
                              c->index, (unsigned long long)s->serial, s->premultiplied);
                s->compositor = true;
            }
            uint64_t begin = d11_key ? mime_now_ns() : 0;
            uint64_t saved = t_d11_key;
            t_d11_key = d11_key;
            result = can_present(w) ? VK_NOT_READY : VK_ERROR_EXTENSION_NOT_PRESENT;
            present_one(c, queue, family, &waits, s, index, &target, nullptr, checked ? &result : nullptr);
            t_d11_key = saved;
            if (d11_key)
                MhpD11Record(c->profile, &(MhpD11Row){
                    .key = d11_key, .swapchain = s->serial, .index = index, .at_ns = begin,
                    .total_ns = mime_now_ns() - begin, .span = MHP_D11_JOB,
                });
            waits.count = 0;
            continue;
        }
        PresentJob *job = calloc(1, sizeof(*job));
        if (!job) {
            if (d12_slot != MVK_D12_NO_SLOT)
                mvk_d12_submit_failed(c, d12_slot, VK_ERROR_OUT_OF_HOST_MEMORY);
            else
                early_acquire_failed(c, w->early_acquire, VK_ERROR_OUT_OF_HOST_MEMORY, "present job allocation");
            break;
        }
        *job = (PresentJob){nullptr, s, index, target, queue, family, ready};
        job->direct_wait = direct ? waits.semaphores[0] : VK_NULL_HANDLE;
        job->d12_slot = d12_slot;
        job->d11_key = d11_key;
        job->fifo_handoff = fifo_job && ready_submitted;
        /* Direct jobs already own a wait semaphore for this virtual image.
         * Its release is on the copy submission, before native QueuePresent. */
        if (w->early_acquire && (early_fifo || direct)) {
            job->release_ticket = MvkReleaseBegin(w->early_acquire, &s->release[index]);
            if (!job->release_ticket) {
                early_acquire_failed(c, w->early_acquire, VK_ERROR_DEVICE_LOST, "duplicate release ticket");
                free(job);
                break;
            }
            if (early_fifo && !w->early_audited) {
                mime_info("vulkan: DX11 FIFO early acquire active conn=%u", c->index);
                w->early_audited = true;
            }
        }
        s->pending[index] = true;
        pthread_mutex_lock(&w->lock);
        s->queued[index]++;
        wsi_profile_enqueue(c, w, job);
        if (w->last)
            w->last->next = job;
        else
            w->first = job;
        w->last = job;
        pthread_cond_broadcast(&w->cond);
        pthread_mutex_unlock(&w->lock);
    }
reply:
    if (checked) {
        MvkEncoder *e = mvk_reply_begin(call);
        mvk_put_u32(e, (uint32_t)result);
        mvk_reply_end(call);
    }
}

static bool keep_shown(MvkConnection *c, Presenter *p, uint64_t deadline);

/* Most acquires reuse an older image. On the exceptional reuse of the displayed
 * image, save it before the acquire can let the guest write to it again. */
static void retain_direct_frame(MvkConnection *c, Swapchain *s, uint32_t index)
{
    if (!s->guest_rendered || !__atomic_load_n(&s->shown_refs[index], __ATOMIC_ACQUIRE))
        return;
    Presenter *presenters[MAX_PRESENTERS];
    uint32_t count = 0;
    pthread_mutex_lock(&g_presenters_lock);
    for (uint32_t i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (p && p->conn == c) {
            p->refs++;
            presenters[count++] = p;
        }
    }
    pthread_mutex_unlock(&g_presenters_lock);
    for (uint32_t i = 0; i < count; i++) {
        Presenter *p = presenters[i];
        pthread_mutex_lock(&p->lock);
        if (p->shown_from == s && p->shown_index == index && !p->shown_snapshot) {
            if (p->last_valid || keep_shown(c, p, mime_now_ns() + ACQUIRE_TIMEOUT_NS)) {
                p->shown_snapshot = true;
                __atomic_sub_fetch(&s->shown_refs[index], 1, __ATOMIC_RELEASE);
                MhpCount(c->profile, "wsi_direct_retained_frames", 1);
            } else {
                clear_shown(p);
                pthread_mutex_lock(&p->info_lock);
                p->info_valid = false;
                pthread_mutex_unlock(&p->info_lock);
            }
        }
        pthread_mutex_unlock(&p->lock);
        presenter_put(c, p);
    }
}

/* (swapchain id, index, semaphore id, fence id): the guest's acquire, signaled once the image is free. */
void mvk_wsi_acquire(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    Swapchain *s = (Swapchain *)(uintptr_t)mvk_get_handle(d, 0);
    uint32_t index = mvk_get_u32(d);
    VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(d, 0);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    VkResult result = VK_ERROR_DEVICE_LOST;
    if (d->error || !s || index >= s->count || !c->queue_count)
        goto reply;
    bool profile = c->profile != nullptr;
    uint64_t d11_key = profile ? mvk_wsi_get_trace(d) : 0;
    uint64_t begin = profile ? mime_now_ns() : 0, mark = begin;
    uint64_t wlock_ns = 0, queued_ns = 0, setup_ns = 0, qlock_ns = 0, submit_ns = 0;
    uint64_t job_id = 0, qlock_at_ns = 0;
    uintptr_t queue_mutex = 0;
    uint32_t queued_rounds = 0;
    /* The release signal must already be submitted before queuing the GPU
     * wait. A ticket proves that, not that the image is already GPU-idle. */
    MvkWsi *w = c->wsi;
    uint64_t ticket = 0;
    if (w && w->early_acquire && (s->d3d11_fifo || s->image_semaphore ||
                                 __atomic_load_n(&s->d3d12, __ATOMIC_RELAXED))) {
        if (MvkReleaseAwait(w->early_acquire, &s->release[index], &ticket) == MVK_RELEASE_FAILED)
            goto reply;
        if (profile) {
            uint64_t now = mime_now_ns();
            queued_ns = now - mark;
            mark = now;
        }
    }
    if (w && __atomic_load_n(&w->running, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&w->lock);
        if (profile) {
            uint64_t now = mime_now_ns();
            wlock_ns = now - mark;
            mark = now;
            job_id = s->profile_job_id[index];
        }
        while (!ticket && s->queued[index]) {
            if (profile)
                queued_rounds++;
            pthread_cond_wait(&w->cond, &w->lock);
        }
        if (profile) {
            uint64_t now = mime_now_ns();
            queued_ns += now - mark;
            mark = now;
        }
        pthread_mutex_unlock(&w->lock);
    }
    retain_direct_frame(c, s, index);
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    bool wait = ticket || s->pending[index];
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO,
                           nullptr,
                           wait,
                           &s->released[index],
                           &stage,
                           0,
                           nullptr,
                           semaphore != VK_NULL_HANDLE,
                           &semaphore};
    result = VK_SUCCESS;
    if (wait || semaphore || fence) {
        if (profile) {
            uint64_t now = mime_now_ns();
            setup_ns = now - mark;
            mark = qlock_at_ns = now;
        }
        MvkQueueGuard guard = MvkQueueEnter(c, c->queues[0].queue);
        if (profile) {
            uint64_t now = mime_now_ns();
            qlock_ns = now - mark;
            mark = now;
            queue_mutex = (uintptr_t)guard.mutex;
        }
        result = c->fn.vkQueueSubmit(c->queues[0].queue, 1, &submit, fence);
        if (profile) {
            uint64_t now = mime_now_ns();
            submit_ns = now - mark;
            mark = now;
        }
        MvkQueueLeave(&guard);
        if (result == VK_SUCCESS) {
            if (ticket && !MvkReleaseConsume(w->early_acquire, &s->release[index], ticket))
                early_acquire_failed(c, w->early_acquire, VK_ERROR_DEVICE_LOST, "release ticket consume");
            s->pending[index] = false;
        } else if (ticket) {
            early_acquire_failed(c, w->early_acquire, result, "virtual acquire submit");
        }
    }
    if (profile) {
        uint64_t end = mime_now_ns();
        MhpAdd(c->profile, "wsi_virtual_acquire_wlock", wlock_ns);
        MhpAdd(c->profile, "wsi_virtual_acquire_queued", queued_ns);
        MhpAdd(c->profile, "wsi_virtual_acquire_setup", setup_ns);
        MhpAdd(c->profile, "wsi_virtual_acquire_queue_lock", qlock_ns);
        MhpAdd(c->profile, "wsi_virtual_acquire_submit", submit_ns);
        MhpAdd(c->profile, "wsi_virtual_acquire_finish", end - mark);
        MhpAdd(c->profile, "wsi_virtual_acquire_total", end - begin);
        MhpCount(c->profile, "wsi_virtual_acquire_calls", 1);
        MhpCount(c->profile, "wsi_virtual_acquire_queued_rounds", queued_rounds);
        MhpCount(c->profile, "wsi_virtual_acquire_wait_release", wait);
        MhpCount(c->profile, "wsi_virtual_acquire_submit_failed", result != VK_SUCCESS);
        if (d11_key)
            MhpD11Record(c->profile, &(MhpD11Row){
                .key = d11_key, .swapchain = s->serial, .index = index, .at_ns = begin,
                .total_ns = end - begin, .span = MHP_D11_ACQUIRE,
                .queue = (uintptr_t)c->queues[0].queue, .queue_mutex = queue_mutex,
                .acquire = {.queued_ns = queued_ns, .queue_lock_ns = qlock_ns, .submit_ns = submit_ns,
                            .queue_lock_at_ns = qlock_at_ns, .early = ticket != 0, .result = result},
            });
        if (job_id && !(job_id % 64))
            MhpTrace(c->profile, "wsi_virtual_acquire", job_id, s->serial, index, begin, end - begin,
                     wsi_profile_extra(s, nullptr, false));
    }
reply:
    if (call->header.reply != MVK_NO_REPLY) {
        MvkEncoder *e = mvk_reply_begin(call);
        mvk_put_u32(e, (uint32_t)result);
        mvk_reply_end(call);
    }
}

/* no presenter keeps the images of a swapchain that goes. */
static void forget_shown(MvkConnection *c, Swapchain *s)
{
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->conn != c)
            continue;
        pthread_mutex_lock(&p->lock);
        if (p->shown_from == s)
            clear_shown(p);
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
}

static void free_swapchain(MvkConnection *c, Swapchain *s)
{
    MvkWsi *w = c->wsi;
    if (w) {
        pthread_mutex_lock(&w->lock);
        s->reshow_closed = true;
        pthread_mutex_unlock(&w->lock);
    }
    mvk_wsi_drain(c);
    MvkDeviceGuard guard = MvkDeviceEnter(c);
    c->fn.vkDeviceWaitIdle(c->device);
    MvkDeviceLeave(&guard);
    forget_shown(c, s);
    if (s->presenter) {
        pthread_mutex_lock(&s->presenter->lock);
        if (s->presenter->owner == s->serial)
            s->presenter->owner = 0;
        pthread_mutex_unlock(&s->presenter->lock);
        presenter_park(c, s->presenter);
    }
    destroy_swapchain_images(c, s);
    free(s);
}

/* (swapchain id) */
void mvk_wsi_destroy_swapchain(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    Swapchain *s = (Swapchain *)(uintptr_t)mvk_lookup(c, id);
    if (!s || call->in.error)
        return;
    MvkWsi *w = c->wsi;
    for (Swapchain **it = w ? &w->swapchains : nullptr; it && *it; it = &(*it)->next) {
        if (*it == s) {
            *it = s->next;
            break;
        }
    }
    for (uint32_t i = 0; i < s->count; i++)
        mvk_bind(c, s->image_ids[i], 0);
    mvk_bind(c, id, 0);
    free_swapchain(c, s);
}

void mvk_wsi_close(MvkConnection *c)
{
    MvkWsi *w = c->wsi;
    if (!w)
        return;
    pthread_mutex_lock(&g_capture_drain_lock);
    w->capture_drain_closed = true;
    pthread_mutex_unlock(&g_capture_drain_lock);
    stop_presenting(c);
    while (w->swapchains) {
        Swapchain *s = w->swapchains;
        w->swapchains = s->next;
        free_swapchain(c, s);
    }
    stop_parking(c);
    convert_destroy(c, w);
    pthread_mutex_destroy(&w->park_lock);
    pthread_cond_destroy(&w->park_cond);
    pthread_mutex_destroy(&w->convert_lock);
    pthread_mutex_destroy(&w->lock);
    pthread_cond_destroy(&w->cond);
    MvkReleaseDestroy(w->early_acquire);
    pthread_mutex_lock(&g_capture_drain_lock);
    __atomic_store_n(&c->wsi, nullptr, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_capture_drain_lock);
    free(w);
}

/* ------------------------------------------------------------------ images of the host's own. */

MvkImageChain *mvk_wsi_chain_create(MvkConnection *c, VkImage image, VkFormat format, VkExtent2D extent)
{
    if (!wsi_of(c))
        return nullptr;
    Swapchain *s = calloc(1, sizeof(*s));
    if (!s)
        return nullptr;
    s->serial = __atomic_add_fetch(&g_swapchain_serial, 1, __ATOMIC_RELAXED);
    s->format = format;
    s->extent = extent;
    s->mode = VK_PRESENT_MODE_FIFO_KHR;
    s->count = 1;
    s->images[0] = image;
    s->flip = true;
    s->released[0] = new_semaphore(c);
    if (!s->released[0]) {
        free(s);
        return nullptr;
    }
    return s;
}

/* presents a host-owned image after waiting for rendered. */
void mvk_wsi_chain_present(MvkConnection *c, MvkImageChain *s, VkQueue queue, uint32_t family, VkSemaphore rendered,
                           const MvkTarget *target, bool sync)
{
    MvkWsi *w = wsi_of(c);
    if (!w || s->pending[0])
        return;
    s->mode = sync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    Waits waits = {};
    if (rendered) {
        waits.semaphores[0] = rendered;
        waits.stages[0] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        waits.count = 1;
    }
    if (!start_presenting(c, w)) {
        present_one(c, queue, family, &waits, s, 0, target, nullptr, nullptr);
        return;
    }
    uint64_t ready = 0;
    if (waits.count) {
        ready = ++w->ready_value;
        VkTimelineSemaphoreSubmitInfo values = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, waits.count,
                                                waits.values, 1, &ready};
        VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &values, waits.count, waits.semaphores, waits.stages,
                               0, nullptr, 1, &w->ready};
        submit_locked(c, queue, &submit, VK_NULL_HANDLE);
    }
    PresentJob *job = calloc(1, sizeof(*job));
    if (!job)
        return;
    *job = (PresentJob){nullptr, s, 0, *target, queue, family, ready};
    s->pending[0] = true;
    pthread_mutex_lock(&w->lock);
    s->queued[0]++;
    wsi_profile_enqueue(c, w, job);
    if (w->last)
        w->last->next = job;
    else
        w->first = job;
    w->last = job;
    pthread_cond_broadcast(&w->cond);
    pthread_mutex_unlock(&w->lock);
}

/* returns the semaphore for the next render after its present is submitted, or null. */
VkSemaphore mvk_wsi_chain_acquire(MvkConnection *c, MvkImageChain *s)
{
    MvkWsi *w = c->wsi;
    if (w && __atomic_load_n(&w->running, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&w->lock);
        while (s->queued[0])
            pthread_cond_wait(&w->cond, &w->lock);
        pthread_mutex_unlock(&w->lock);
    }
    if (!s->pending[0])
        return VK_NULL_HANDLE;
    s->pending[0] = false;
    return s->released[0];
}

/* the image stays the caller's. */
void mvk_wsi_chain_destroy(MvkConnection *c, MvkImageChain *s)
{
    if (!s)
        return;
    s->images[0] = VK_NULL_HANDLE;
    free_swapchain(c, s);
}

/* ------------------------------------------------------------------ readback. */

/* rows of 32 bit pixels with the alpha forced to opaque, which is what the guest composes them as. */
static void copy_opaque(void *pixels, uint32_t stride, const uint8_t *from, uint32_t width, uint32_t height)
{
    for (uint32_t y = 0; y < height; y++) {
        uint32_t *to = (uint32_t *)((uint8_t *)pixels + (size_t)y * stride);
        const uint32_t *in = (const uint32_t *)(from + (size_t)y * width * 4);
        for (uint32_t x = 0; x < width; x++)
            to[x] = in[x] | 0xFF000000u;
    }
}

/* runs commands on the queue of the last present and waits for them, under the presenter's lock. */
static bool run_once(MvkConnection *c, Presenter *p, VkQueue queue, uint64_t deadline,
                     void (*fill)(MvkConnection *c, Presenter *p, VkCommandBuffer cmd))
{
    VkCommandBuffer cmd;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, p->pool,
                                      VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (c->fn.vkAllocateCommandBuffers(c->device, &ai, &cmd) != VK_SUCCESS)
        return false;
    VkFence fence;
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (c->fn.vkCreateFence(c->device, &fi, nullptr, &fence) != VK_SUCCESS) {
        c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &cmd);
        return false;
    }
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkResult result = c->fn.vkBeginCommandBuffer(cmd, &begin);
    if (result == VK_SUCCESS) {
        fill(c, p, cmd);
        result = c->fn.vkEndCommandBuffer(cmd);
    }
    MvkQueueGuard guard = {};
    if (result == VK_SUCCESS && queue && time_left(deadline) && MvkQueueTryUntil(c, queue, deadline, &guard)) {
        VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
        result = c->fn.vkQueueSubmit(queue, 1, &submit, fence);
        MvkQueueLeave(&guard);
        if (result == VK_SUCCESS) {
            p->pending_copy = cmd;
            p->pending_copy_fence = fence;
            return finish_copy(c, p, time_left(deadline)) == VK_SUCCESS;
        }
    }
    c->fn.vkDestroyFence(c->device, fence, nullptr);
    c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &cmd);
    return false;
}

static void copy_shown(MvkConnection *c, Presenter *p, VkCommandBuffer cmd)
{
    Swapchain *s = p->shown_from;
    VkImage src = s->images[p->shown_index], from = src;
    VkImageLayout layout = s->guest_rendered ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkExtent2D e = p->shown_extent;
    bool flip = s->flip;
    if (p->tone.on) {
        ConvertTarget *t = p->space ? &p->standard : &p->convert;
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        convert_draw(c, cmd, s, p->shown_index, t, p->tone);
        from = t->image;
        flip = false;
    } else if (!s->guest_rendered) {
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    barrier(c, cmd, p->last, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    blit(c, cmd, from, layout, (Box){0, 0, e.width, e.height}, e.width, e.height, p->last, (Box){0, 0, e.width, e.height},
         e.width, e.height, flip);
    barrier(c, cmd, p->last, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    if (!s->guest_rendered)
        release_source(c, cmd, src, p->tone.on);
}

/* the first capture of a window that keeps no copy takes the guest image it last presented, still as it was shown. */
static bool keep_shown(MvkConnection *c, Presenter *p, uint64_t deadline)
{
    Swapchain *s = p->shown_from;
    if (!s || !s->images[p->shown_index] || !p->pool || !p->last_queue)
        return false;
    for (uint32_t i = 0; i < EXPERIMENT_FRAMES; i++)
        if (p->frames[i].fence &&
            c->fn.vkWaitForFences(c->device, 1, &p->frames[i].fence, VK_TRUE, time_left(deadline)) != VK_SUCCESS)
            return false;
    VkFormat format = is_srgb(s->format) ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
    if (!make_last(c, p, p->shown_extent, format))
        return false;
    p->tone = (Tone){};
    MimeMonitorColor ignored;
    if (s->space && convert_target(c, p, p->space ? &p->standard : &p->convert, p->shown_extent, SPACE_SDR))
        p->tone = tone_of(s, display_hdr(&ignored));
    /* Unlike the normal native copy, this rereads a guest image without a
     * fresh ready wait. Order the read on the original rendering queue. */
    VkQueue queue = p->last_queue == MvkFifoQueue(c) ? c->queues[0].queue : p->last_queue;
    if (!run_once(c, p, queue, deadline, copy_shown))
        return false;
    p->last_copy_queue = queue;
    p->last_valid = true;
    return true;
}

static void copy_last(MvkConnection *c, Presenter *p, VkCommandBuffer cmd)
{
    /* the present that wrote the image went first on this queue. */
    barrier(c, cmd, p->last, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy = {
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {p->last_extent.width, p->last_extent.height, 1},
    };
    c->fn.vkCmdCopyImageToBuffer(cmd, p->last, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->readback, 1, &copy);
}

/*
 * copies the last presented image into BGRA rows if capacity permits. returns its size and window-relative
 * client rectangle, or false if the window has no image.
 */
bool mvk_wsi_readback(uint32_t window, uint32_t source, void *pixels, uint32_t capacity_width, uint32_t capacity_height,
                      uint32_t stride, uint32_t *width, uint32_t *height, MimeRect *client, uint64_t *serial)
{
    /* where a window has one presenter, the image is the last one presented and the window it was made for is the one asked. */
    bool layers = mime_ui_vk_layers();
    uint64_t deadline = pixels ? mime_now_ns() + READBACK_TIMEOUT_NS : 0;
    /* the pixels are the last frame the program presented, which may still be on its way. */
    if (pixels)
        mime_vk_sync();
    if (pixels) {
        if (!lock_until(&g_presenters_lock, deadline))
            return false;
    } else {
        pthread_mutex_lock(&g_presenters_lock);
    }
    Presenter *p = nullptr;
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *q = g_presenters[i];
        if (q && q->window == window && (layers ? q->source == source : (!source || q->last_source == source))) {
            p = q;
            p->captures++;
            break;
        }
    }
    pthread_mutex_unlock(&g_presenters_lock);
    if (!p)
        return false;
    MvkConnection *c = p->conn;
    bool ok = false;
    if (!pixels) {
        /* reads size and serial without waiting for presentation. */
        pthread_mutex_lock(&p->info_lock);
        ok = p->info_valid;
        if (ok) {
            *width = p->info_width;
            *height = p->info_height;
            *client = p->info_client;
            *serial = p->info_serial;
        }
        pthread_mutex_unlock(&p->info_lock);
        goto done;
    }
    if (!lock_until(&p->lock, deadline))
        goto done;
    p->want_last_until = mime_now_ns() + LAST_KEEP_NS;
    if (MvkReleaseFailed(c->wsi->early_acquire) || finish_copy(c, p, 0) != VK_SUCCESS ||
        (!p->last_valid && !keep_shown(c, p, deadline)) || !p->pool || !p->last_queue)
        goto out;
    *width = p->last_extent.width;
    *height = p->last_extent.height;
    *client = p->last_client;
    *serial = p->last_serial;
    if (!pixels || p->last_extent.width > capacity_width || p->last_extent.height > capacity_height) {
        ok = true;
        goto out;
    }
    VkDeviceSize size = (VkDeviceSize)p->last_extent.width * p->last_extent.height * 4;
    /* reuse cached readback for an unchanged image, avoiding GPU work. */
    if (p->readback_serial == p->last_serial && p->readback_size >= size) {
        copy_opaque(pixels, stride, p->readback_map, p->last_extent.width, p->last_extent.height);
        ok = true;
        goto out;
    }
    if (p->readback_size < size) {
        p->readback_serial = 0;
        if (p->readback)
            c->fn.vkDestroyBuffer(c->device, p->readback, nullptr);
        if (p->readback_memory)
            c->fn.vkFreeMemory(c->device, p->readback_memory, nullptr);
        p->readback = VK_NULL_HANDLE;
        p->readback_memory = VK_NULL_HANDLE;
        p->readback_size = 0;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                 VK_SHARING_MODE_EXCLUSIVE};
        if (c->fn.vkCreateBuffer(c->device, &bi, nullptr, &p->readback) != VK_SUCCESS)
            goto out;
        VkMemoryRequirements req;
        c->fn.vkGetBufferMemoryRequirements(c->device, p->readback, &req);
        /* cached memory, which reads at the speed of a copy: write combined memory reads at a few hundred megabytes a second. */
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        int32_t type = memory_type(c, req.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        p->readback_coherent = type >= 0;
        if (type < 0)
            type = memory_type(c, req.memoryTypeBits, host);
        if (type < 0) {
            type = memory_type(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            p->readback_coherent = true;
        }
        VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
        if (type < 0 || c->fn.vkAllocateMemory(c->device, &alloc, nullptr, &p->readback_memory) != VK_SUCCESS ||
            c->fn.vkBindBufferMemory(c->device, p->readback, p->readback_memory, 0) != VK_SUCCESS ||
            c->fn.vkMapMemory(c->device, p->readback_memory, 0, VK_WHOLE_SIZE, 0, (void **)&p->readback_map) !=
                VK_SUCCESS)
            goto out;
        p->readback_size = size;
    }
    if (run_once(c, p, p->last_copy_queue, deadline, copy_last)) {
        if (!p->readback_coherent) {
            VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, p->readback_memory, 0,
                                         VK_WHOLE_SIZE};
            c->fn.vkInvalidateMappedMemoryRanges(c->device, 1, &range);
        }
        copy_opaque(pixels, stride, p->readback_map, p->last_extent.width, p->last_extent.height);
        p->readback_serial = p->last_serial;
        ok = true;
    }
out:
    pthread_mutex_unlock(&p->lock);
done:
    pthread_mutex_lock(&g_presenters_lock);
    if (!--p->captures && !p->refs)
        pthread_cond_broadcast(&g_capture_done);
    pthread_mutex_unlock(&g_presenters_lock);
    return ok;
}

/* a window that presents moved, was hidden, or was covered: its layer follows without waiting for the next present. */
void mime_vk_layer(const MimeWinLayer *layer)
{
    if (!mime_ui_vk_layers())
        return;
    pthread_mutex_lock(&g_presenters_lock);
    Presenter *p = nullptr;
    for (int i = 0; i < MAX_PRESENTERS && !p; i++)
        if (g_presenters[i] && g_presenters[i]->window == layer->window_id && g_presenters[i]->source == layer->source)
            p = g_presenters[i];
    MvkTarget t = {layer->window_id, layer->source, layer->order, layer->client, layer->visible, layer->stamp};
    MimeRect area = shown_area(&t);
    bool visible = area.right > area.left;
    if (p) {
        p->refs++;
        p->placed = t;
        pthread_mutex_lock(&p->lock);
        if (!visible) {
            p->needs_reshow = true;
        } else if (p->shown_from) {
            MimeRect last = shown_area(&p->last_target);
            if (last.right <= last.left || memcmp(&area, &last, sizeof(area)) != 0 ||
                memcmp(&t.client, &p->last_target.client, sizeof(t.client)) != 0)
                p->needs_reshow = true;
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    if (!p)
        return;
    MimeUiPlace place = {t.client, t.visible, t.order, t.stamp, layer->follows != 0, layer->hidden,
                         MIME_MIN(layer->hidden_count, MIME_LAYER_HIDDEN_MAX)};
    mime_ui_vk_place(t.window, t.source, &place);
    if (visible)
        presenter_try_reshow(p);
    presenter_put(p->conn, p);
}
