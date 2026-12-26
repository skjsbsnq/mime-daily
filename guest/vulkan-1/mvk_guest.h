/* vulkan-1.dll: the guest vulkan api, run by the host driver over the mime/mvk_wire.h wire. */
#ifndef MVK_GUEST_H
#define MVK_GUEST_H

#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

#define VK_USE_PLATFORM_WIN32_KHR 1
#include <mime/mvk_wire.h>
#include <vulkan/vulkan_win32.h>

#include "mvk_protocol.h"
#include "mvk_guest_out.h"

#define MVK_LOADER_MAGIC 0x01CDC0DEu

/* every dispatchable object: what loaders expect first, then the wire id. */
typedef struct MvkObject {
    uintptr_t loader_magic;
    uint64_t id;
} MvkObject;

struct VkInstance_T {
    MvkObject obj;
    uint32_t api_version;
    uint32_t physical_count;
    struct VkPhysicalDevice_T *physical[16];
};

typedef struct MvkPhysicalCache MvkPhysicalCache;

struct VkPhysicalDevice_T {
    MvkObject obj;
    VkInstance instance;
    uint32_t boot_index;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceMemoryProperties memory;
    uint32_t memory_known;
    uint32_t importable_types; /* ordinary guest RAM imports, independent of placement */
    uint32_t vram_types; /* non-importable memory types supporting placed mappings */
    MvkPhysicalCache *cache;
};

struct VkQueue_T {
    MvkObject obj;
    VkDevice device;
    uint32_t family, index, flags;
    struct VkQueue_T *next;
    /* the timeline semaphore its fenced submits signal, see vkQueueSubmit: 1 made, -1 none, 0 not tried. */
    int fence_state;
    int fence_slot;
    uint64_t fence_timeline, fence_value;
};

typedef struct MvkStreamPool MvkStreamPool;
typedef struct MvkDeviceCache MvkDeviceCache;

#define MVK_BEGIN_MAX 512

struct VkDevice_T {
    MvkObject obj;
    VkPhysicalDevice physical;
    uint32_t vram_types; /* keep routing writes to existing mappings after a later map failure */
    BOOL vram_failed;    /* only affects admission of new placements */
    struct VkQueue_T *queues;
    MvkStreamPool *streams;
    MvkDeviceCache *cache;
};

struct VkCommandBuffer_T {
    MvkObject obj;
    VkDevice device;
    uint64_t pool;
    struct VkCommandBuffer_T *pool_next;
    VkCommandBufferLevel level;
    /* guest memory chunks the host reads when the buffer ends. */
    MvkStreamChunk *first, *last;
    uint64_t first_pa, last_pa;
    uint64_t bytes;
    uint32_t begin_size;
    _Alignas(8) uint8_t begin[MVK_BEGIN_MAX];
    uint8_t *begin_heap;
    size_t begin_capacity;
    int record_failed;
    int recording;
    /* the record being encoded is in the stream's last chunk or in scratch memory. */
    struct Stream *stream;
    MvkStreamChunk *cur_chunk;
    MvkEncoder enc;
    int in_place;
    uint8_t *scratch;
    size_t scratch_size;
};

/* main.c: the connection and calls. */
BOOL mvk_connect(void);
uint64_t mvk_new_id(void);
void mvk_free_id(uint64_t id);
MvkEncoder *mvk_call_begin(uint32_t op);
BOOL mvk_call_end(MvkEncoder *e);
MvkDecoder *mvk_call_wait(MvkEncoder *e);
VkResult mvk_call_result(MvkEncoder *e);
VkResult mvk_build_status(uint64_t before, uint64_t last);
void mvk_call_done(MvkDecoder *d);
uint64_t mvk_last_serial(void);
void mvk_wait_serial(uint64_t serial);
uint64_t mvk_events(void);
void mvk_wait_events_enter(void);
void mvk_wait_events_leave(void);
/* header slots of mirrored timeline semaphores. */
volatile uint64_t *mvk_mirrors(void);
volatile uint64_t *mvk_mirror_wake(void);
uint64_t mvk_done_serial(void);
BOOL mvk_lost(void);
/* the process allocated or freed device memory, so a budget read before is stale. */
void mvk_memory_changed(void);
NTSTATUS mvk_wait_events(uint64_t seen, ULONG timeout_ms, BOOL spin, HANDLE interrupt);
static inline void mvk_spin(unsigned round)
{
#if defined(__x86_64__) || defined(__i386__)
    if (round % 64 == 63) {
        for (uint64_t since = __builtin_ia32_rdtsc(); __builtin_ia32_rdtsc() - since < 512;)
            ;
        return;
    }
#endif
    YieldProcessor();
}
void *mvk_block_alloc(SIZE_T size, ULONG64 *pa);
void mvk_block_free(void *base);
void mvk_block_free_after(void *base, uint64_t serial);
void mvk_log(const char *fmt, ...);
void mvk_fence_host(VkFence fence);

/* input chains are encoded, output chains are described then filled. */
void mvk_put_chain(MvkEncoder *e, const void *next);
void mvk_put_out_shape(MvkEncoder *e, const VkBaseOutStructure *s);
void mvk_out_chain(MvkDecoder *d, void *next);
void mvk_out_chain_struct(MvkDecoder *d, VkBaseOutStructure *s);
void mvk_skip_pointer(MvkDecoder *d);
uint64_t mvk_dispatch_id(const void *object);

/* commands go to the command buffer's stream. */
int mvk_cmd_spill(MvkEncoder *e, size_t n);
MvkEncoder *mvk_cmd_begin_slow(VkCommandBuffer buffer, uint32_t op);
void mvk_cmd_end_slow(VkCommandBuffer buffer, MvkEncoder *e);

static inline MvkEncoder *mvk_cmd_begin(VkCommandBuffer buffer, uint32_t op)
{
    MvkStreamChunk *mem;
    if (__builtin_expect(buffer && buffer->recording && !buffer->record_failed &&
                         (mem = buffer->cur_chunk) != nullptr, 1)) {
        uint32_t used = mem->used;
        size_t room = (MVK_STREAM_CHUNK - sizeof(MvkStreamChunk)) - used;
        if (__builtin_expect(room >= 256u, 1)) {
            uint8_t *at = (uint8_t *)(mem + 1) + used;
            MvkEncoder *e = &buffer->enc;
            e->start = at;
            e->p = at + sizeof(MvkStreamCommand);
            e->end = at + room;
            e->overflow = 0;
            e->owner = buffer;
            e->grow = mvk_cmd_spill;
            buffer->in_place = 1;
            ((MvkStreamCommand *)at)->op = op;
            return e;
        }
    }
    return mvk_cmd_begin_slow(buffer, op);
}

static inline void mvk_cmd_end(VkCommandBuffer buffer, MvkEncoder *e)
{
    if (__builtin_expect(buffer->in_place && !e->overflow, 1)) {
        size_t len = (size_t)(e->p - e->start);
        size_t pad = (size_t)(-(uintptr_t)len) & 7u;
        if (__builtin_expect((size_t)(e->end - e->p) >= pad, 1)) {
            for (size_t i = 0; i < pad; i++)
                e->p[i] = 0;
            uint32_t size = (uint32_t)(len + pad);
            ((MvkStreamCommand *)e->start)->size = size;
            buffer->cur_chunk->used += size;
            buffer->bytes += size;
            return;
        }
    }
    mvk_cmd_end_slow(buffer, e);
}

typedef struct MvkProc {
    const char *name;
    PFN_vkVoidFunction fn;
    /* its first argument is a physical device, set in the generated table only. */
    int physical;
} MvkProc;
extern const MvkProc mvk_procs[];
extern const size_t mvk_proc_count;
/* video.c: private commands. */
extern const MvkProc mvk_video_procs[];
/* share.c: memory and semaphores shared with other processes' devices. */
extern const MvkProc mvk_share_procs[];
extern const MvkProc mvk_wsi_procs[];
VKAPI_ATTR VkResult VKAPI_CALL mvk_queue_bind_sparse_checked(VkQueue, uint32_t, const VkBindSparseInfo *, VkFence);
VKAPI_ATTR VkResult VKAPI_CALL mvk_queue_submit2_checked(VkQueue, uint32_t, const VkSubmitInfo2 *, VkFence);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d3d11_wait_present_serial(VkDevice, const VkSemaphoreWaitInfo *, uint64_t);
VKAPI_ATTR uint32_t VKAPI_CALL mvk_d12_reserve_slot(void);
VKAPI_ATTR void VKAPI_CALL mvk_d12_release_slot(uint32_t slot);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_submit_status(uint32_t slot, VkBool32 drain);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_queue_submit2(VkQueue, uint32_t, const VkSubmitInfo2 *, uint32_t, VkBool32);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_present(VkQueue, const VkPresentInfoKHR *, uint32_t);
VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_wait_semaphores(VkDevice, const VkSemaphoreWaitInfo *, uint64_t, HANDLE);
VKAPI_ATTR VkResult VKAPI_CALL vkMxWriteDescriptors(VkDevice, uint32_t, const VkSamplerCreateInfo *,
                                                           const VkResourceDescriptorInfoEXT *,
                                                           const VkHostAddressRangeEXT *);
VKAPI_ATTR VkResult VKAPI_CALL mvk_create_d3d11_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                                     const VkAllocationCallbacks *allocator, VkDevice *out);
VKAPI_ATTR VkResult VKAPI_CALL mvk_create_d3d12_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                                     const VkAllocationCallbacks *allocator, VkDevice *out);

/* generated entry points the hand written ones extend. */
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice physical,
                                                                       VkPhysicalDeviceMemoryProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice physical,
                                                                        VkPhysicalDeviceMemoryProperties2 *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceProperties(VkPhysicalDevice physical,
                                                                 VkPhysicalDeviceProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceProperties2(VkPhysicalDevice physical,
                                                                  VkPhysicalDeviceProperties2 *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceFeatures(VkPhysicalDevice physical,
                                                               VkPhysicalDeviceFeatures *features);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceFeatures2(VkPhysicalDevice physical,
                                                                VkPhysicalDeviceFeatures2 *features);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice physical, VkFormat format,
                                                                       VkFormatProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice physical, VkFormat format,
                                                                        VkFormatProperties2 *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice physical, uint32_t *count,
                                                                            VkQueueFamilyProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice physical, uint32_t *count,
                                                                             VkQueueFamilyProperties2 *properties);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkGetPhysicalDeviceImageFormatProperties(
    VkPhysicalDevice physical, VkFormat format, VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage,
    VkImageCreateFlags flags, VkImageFormatProperties *properties);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkGetPhysicalDeviceImageFormatProperties2(
    VkPhysicalDevice physical, const VkPhysicalDeviceImageFormatInfo2 *info, VkImageFormatProperties2 *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties(
    VkPhysicalDevice physical, VkFormat format, VkImageType type, VkSampleCountFlagBits samples,
    VkImageUsageFlags usage, VkImageTiling tiling, uint32_t *count, VkSparseImageFormatProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties2(
    VkPhysicalDevice physical, const VkPhysicalDeviceSparseImageFormatInfo2 *info, uint32_t *count,
    VkSparseImageFormatProperties2 *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceExternalBufferProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalBufferInfo *info, VkExternalBufferProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceExternalFenceProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalFenceInfo *info, VkExternalFenceProperties *properties);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetPhysicalDeviceExternalSemaphoreProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalSemaphoreInfo *info,
    VkExternalSemaphoreProperties *properties);
VKAPI_ATTR VkDeviceSize VKAPI_CALL mvk_raw_vkGetPhysicalDeviceDescriptorSizeEXT(VkPhysicalDevice physical,
                                                                                VkDescriptorType type);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *info,
                                                           const VkAllocationCallbacks *allocator, VkCommandPool *pool);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateDescriptorSetLayout(VkDevice device,
                                                                   const VkDescriptorSetLayoutCreateInfo *info,
                                                                   const VkAllocationCallbacks *allocator,
                                                                   VkDescriptorSetLayout *layout);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkDestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout,
                                                                const VkAllocationCallbacks *allocator);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
                                                      const VkAllocationCallbacks *allocator, VkBuffer *buffer);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkDestroyBuffer(VkDevice device, VkBuffer buffer,
                                                   const VkAllocationCallbacks *allocator);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetBufferMemoryRequirements(VkDevice device, VkBuffer buffer,
                                                                 VkMemoryRequirements *requirements);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetBufferMemoryRequirements2(VkDevice device,
                                                                  const VkBufferMemoryRequirementsInfo2 *info,
                                                                  VkMemoryRequirements2 *requirements);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetDeviceBufferMemoryRequirements(VkDevice device,
                                                                       const VkDeviceBufferMemoryRequirements *info,
                                                                       VkMemoryRequirements2 *requirements);
VKAPI_ATTR VkDeviceAddress VKAPI_CALL mvk_raw_vkGetBufferDeviceAddress(VkDevice device,
                                                                       const VkBufferDeviceAddressInfo *info);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateImage(VkDevice device, const VkImageCreateInfo *info,
                                                     const VkAllocationCallbacks *allocator, VkImage *image);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkDestroyImage(VkDevice device, VkImage image,
                                                  const VkAllocationCallbacks *allocator);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetImageMemoryRequirements(VkDevice device, VkImage image,
                                                                VkMemoryRequirements *requirements);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetImageMemoryRequirements2(VkDevice device,
                                                                 const VkImageMemoryRequirementsInfo2 *info,
                                                                 VkMemoryRequirements2 *requirements);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetDeviceImageMemoryRequirements(VkDevice device,
                                                                      const VkDeviceImageMemoryRequirements *info,
                                                                      VkMemoryRequirements2 *requirements);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetDescriptorSetLayoutSizeEXT(VkDevice device, VkDescriptorSetLayout layout,
                                                                   VkDeviceSize *size);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetDescriptorSetLayoutBindingOffsetEXT(VkDevice device,
                                                                            VkDescriptorSetLayout layout,
                                                                            uint32_t binding, VkDeviceSize *offset);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateRenderPass(VkDevice device, const VkRenderPassCreateInfo *info,
                                                          const VkAllocationCallbacks *allocator,
                                                          VkRenderPass *render_pass);
VKAPI_ATTR VkResult VKAPI_CALL mvk_raw_vkCreateRenderPass2(VkDevice device, const VkRenderPassCreateInfo2 *info,
                                                           const VkAllocationCallbacks *allocator,
                                                           VkRenderPass *render_pass);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkDestroyRenderPass(VkDevice device, VkRenderPass render_pass,
                                                       const VkAllocationCallbacks *allocator);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetRenderAreaGranularity(VkDevice device, VkRenderPass render_pass,
                                                              VkExtent2D *granularity);
VKAPI_ATTR void VKAPI_CALL mvk_raw_vkGetDeviceGroupPeerMemoryFeatures(VkDevice device, uint32_t heap_index,
                                                                      uint32_t local_device_index,
                                                                      uint32_t remote_device_index,
                                                                      VkPeerMemoryFeatureFlags *features);


#endif
